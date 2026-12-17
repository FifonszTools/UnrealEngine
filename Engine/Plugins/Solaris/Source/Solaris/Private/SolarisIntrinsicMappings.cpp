// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#if WITH_VERSE_COMPILER

// Must include its own header first
#include "SolarisIntrinsicMappings.h"

#if WITH_VERSE_BPVM
#include "IVerseNativeModule.h"
#include "SolarisArrayLibrary.h"
#include "SolarisMapLibrary.h"
#include "SolarisMathLibrary.h"
#include "SolarisUtilLibrary.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Semantics/SemanticTypes.h"
#include "VerseDynamicallyTypedValueLibrary.h"

SolarisIntrinsicMappings::FSemanticFunctionMap SolarisIntrinsicMappings::MakeSemanticToUnrealFunctionMap(const uLang::CSemanticProgram& Program)
{
	FSemanticFunctionMap Result;

#define GET_FUNCTION_BY_NAME(Class, MethodName) Class::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(Class, MethodName))

	Result.DefaultFunctionMap = TMap<const uLang::CFunction*, UFunction*>
	{
		{ Program._ComparableEqualOp    , GET_FUNCTION_BY_NAME(UVerseDynamicallyTypedValueLibrary, Equal)    },
		{ Program._ComparableNotEqualOp , GET_FUNCTION_BY_NAME(UVerseDynamicallyTypedValueLibrary, NotEqual) },
		{ Program._IntNegateOp          , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , Negate)         },
		{ Program._IntAddOp             , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , Add)            },
		{ Program._IntSubtractOp        , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , Subtract)       },
		{ Program._IntMultiplyOp        , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , Multiply)       },
		{ Program._IntDivideOp          , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , Divide)         },
		{ Program._IntAddAssignOp       , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , AddEquals)      },
		{ Program._IntSubtractAssignOp  , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , SubtractEquals) },
		{ Program._IntMultiplyAssignOp  , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , MultiplyEquals) },
		{ Program._IntGreaterOp         , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , Greater)        },
		{ Program._IntGreaterEqualOp    , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , GreaterEqual)   },
		{ Program._IntLessOp            , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , Less)           },
		{ Program._IntLessEqualOp       , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , LessEqual)      },
		{ Program._IntAbs               , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , Abs)            },
		{ Program._IntBitAnd            , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , BitAnd)         },
		{ Program._IntBitOr             , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , BitOr)          },
		{ Program._IntBitXor            , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , BitXor)         },
		{ Program._IntBitNot            , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , BitNot)         },
		{ Program._IntBitShiftLeft      , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , BitShiftLeft)   },
		{ Program._IntBitShiftRight     , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Int     , BitShiftRight)  },
		{ Program._MakeRationalFromInt  , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Rational, MakeRationalFromInt) },
		{ Program._RationalCeil         , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Rational, Ceil)           },
		{ Program._RationalFloor        , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Rational, Floor)          },
		{ Program._FloatNegateOp        , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , Negate)         },
		{ Program._FloatAddOp           , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , Add)            },
		{ Program._FloatSubtractOp      , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , Subtract)       },
		{ Program._FloatMultiplyOp      , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , Multiply)       },
		{ Program._FloatDivideOp        , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , Divide)         },
		{ Program._FloatAddAssignOp     , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , AddEquals)      },
		{ Program._FloatSubtractAssignOp, GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , SubtractEquals) },
		{ Program._FloatMultiplyAssignOp, GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , MultiplyEquals) },
		{ Program._FloatDivideAssignOp  , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , DivideEquals)   },
		{ Program._FloatGreaterOp       , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , Greater)        },
		{ Program._FloatGreaterEqualOp  , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , GreaterEqual)   },
		{ Program._FloatLessOp          , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , Less)           },
		{ Program._FloatLessEqualOp     , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , LessEqual)      },
		{ Program._FloatAbs             , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , Abs)            },
		{ Program._IntMultiplyFloatOp   , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , MultiplyIntFloat) },
		{ Program._FloatMultiplyIntOp   , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , MultiplyFloatInt) },
		{ Program._FloatToBits          , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , FloatToBits)    },
		{ Program._IntBitsToFloat       , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Float   , BitsToFloat)    },
		{ Program._LogicQueryOp         , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Bool    , Query)          },
		{ Program._OptionQueryOp        , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Option  , Query)          },
		{ Program._WeakMapOp            , GET_FUNCTION_BY_NAME(USolarisWeakMapLibrary      , Type)           },
		{ Program._WeakMapCallOp        , GET_FUNCTION_BY_NAME(USolarisWeakMapLibrary      , Call)           },
		{ Program._WeakMapRefCallOp0    , GET_FUNCTION_BY_NAME(USolarisWeakMapLibrary      , RefCall)        },
		{ Program._FitsInPlayerMap      , GET_FUNCTION_BY_NAME(USolarisWeakMapLibrary      , FitsInPlayerMap) },
		{ Program._MapRefCallOp         , GET_FUNCTION_BY_NAME(USolarisWeakMapLibrary      , RefCall)        },
		{ Program._MapLength            , GET_FUNCTION_BY_NAME(USolarisMapLibrary          , Length)         },
		{ Program._MapConcatenateMaps   , GET_FUNCTION_BY_NAME(USolarisMapLibrary          , Concat)         },
		{ Program._ToCodeUnitFromChar   , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Char    , ToCodeUnit)     },
		{ Program._ToCodePointFromChar32, GET_FUNCTION_BY_NAME(USolarisMathLibrary_Char    , ToCodePoint)    },
		{ Program._ToCharFromInt        , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Char    , ToChar)         },
		{ Program._ToChar32FromInt      , GET_FUNCTION_BY_NAME(USolarisMathLibrary_Char    , ToChar32)       },
		{ Program._ToAsciiChar32FromChar, GET_FUNCTION_BY_NAME(USolarisMathLibrary_Char    , ToAsciiChar32)  },
		{ Program._ToCharsFromChar32, GET_FUNCTION_BY_NAME(USolarisMathLibrary_Char  , ToChars)  },
		{ Program._UnsafeCast           , GET_FUNCTION_BY_NAME(USolarisUtilLibrary         , UnsafeCast)     },
		{ Program._InitializerSelf      , GET_FUNCTION_BY_NAME(USolarisUtilLibrary         , InitializerSelf) },
		{ Program._MapRemoveKey         , GET_FUNCTION_BY_NAME(USolarisMapLibrary          , Remove)         },
		{ Program._WeakMapRemoveKey     , GET_FUNCTION_BY_NAME(USolarisMapLibrary          , Remove)         },
	};

	Result.ArrayFunctionMap = TMap<const uLang::CFunction*, UFunction*>
	{
		{ Program._ArrayAddOp           , GET_FUNCTION_BY_NAME(USolarisArrayLibrary        , Concat)       },
		{ Program._ArrayAddAssignOp     , GET_FUNCTION_BY_NAME(USolarisArrayLibrary        , ConcatEquals) },
		{ Program._ArrayLength          , GET_FUNCTION_BY_NAME(USolarisArrayLibrary        , Length)       },
		{ Program._ArrayCallOp          , GET_FUNCTION_BY_NAME(USolarisArrayLibrary        , Call)         },
		{ Program._ArrayRefCallOp0      , GET_FUNCTION_BY_NAME(USolarisArrayLibrary        , RefCall)      },
	};

	Result.StringFunctionMap = TMap<const uLang::CFunction*, UFunction*>
	{
		{ Program._ArrayAddOp           , GET_FUNCTION_BY_NAME(USolarisMathLibrary_String  , Concat)       },
		{ Program._ArrayAddAssignOp     , GET_FUNCTION_BY_NAME(USolarisMathLibrary_String  , ConcatEquals) },
		{ Program._ArrayLength          , GET_FUNCTION_BY_NAME(USolarisMathLibrary_String  , Length)       },
		{ Program._ArrayCallOp          , GET_FUNCTION_BY_NAME(USolarisMathLibrary_String  , Call)         },
		{ Program._ArrayRefCallOp0      , GET_FUNCTION_BY_NAME(USolarisMathLibrary_String  , RefCall)      },
	};

#undef GET_FUNCTION_BY_NAME

	if (const IVerseNativeModule* NativeModule = IVerseNativeModule::GetPtr())
	{
		NativeModule->AddExtraIntrinsics(Program, Result.ExtraFunctionMap);
	}

	return Result;
}

UFunction* SolarisIntrinsicMappings::FSemanticFunctionMap::LookupSemanticUnrealFunction(
	const uLang::CFunction* SemanticFunction,
	const uLang::CTypeBase* ContextType) const
{
	UFunction* Result = nullptr;

	if (ContextType != nullptr)
	{
		const uLang::CNormalType& ContextValueType = ContextType->GetNormalType().GetReferenceValueType()->GetNormalType();
		if (uLang::SemanticTypeUtils::IsStringType(ContextValueType))
		{
			Result = StringFunctionMap.FindRef(SemanticFunction);
		}
	}

	// if we didn't match the argument as a string, try looking up in the array function map
	if(Result == nullptr)
	{
		Result = ArrayFunctionMap.FindRef(SemanticFunction);
	}

	// if we still didn't find it, search the default map
	if(Result == nullptr)
	{
		Result = DefaultFunctionMap.FindRef(SemanticFunction);
	}
	if (Result == nullptr)
	{
		if (const IVerseNativeModule::FExtraIntrinsic* Extra = ExtraFunctionMap.Find(SemanticFunction))
		{
			Result = Extra->Function;
		}
	}

	return Result;
}
#endif // WITH_VERSE_BPVM

#endif // WITH_VERSE_COMPILER
