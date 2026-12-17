// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// RUN: clang++ -fautortfm -fno-exceptions %linux_x64_options -S -emit-llvm -O2 -o - %s | FileCheck %s %filecheck_options
// RUN: clang-cl %windows_options -fautortfm /c -Xclang -emit-llvm /O2 /Fo%t_winO2.ll %s && FileCheck %s %filecheck_options --input-file=%t_winO2.ll

// Ensure AutoRTFM suppresses dead_on_return on both destructor `this` arguments
// and eligible indirectly passed by-value parameters so stores survive DSE for
// transactional rollback.
// CHECK-NOT: dead_on_return
// CHECK: TakeByValue
// CHECK-NOT: dead_on_return

struct FTracked
{
	int Values[8];
	~FTracked()
	{
		Values[0] = 0;
	}
};

void Sink(int);

void TakeByValue(FTracked Arg)
{
	Sink(Arg.Values[0]);
	Arg.Values[0] = 42;
}

void DestroyInPlace(FTracked* Ptr)
{
	Ptr->~FTracked();
}
