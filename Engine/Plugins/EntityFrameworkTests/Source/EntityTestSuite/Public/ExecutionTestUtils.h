// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "UpdateConnector.h"

/**
 * Test access to the update node behind a connector.
 * Lives in this module so the Entity and the Execution test suites can both use it: ExecutionTestSuite depends on EntityTestSuite.
 */
struct FExecutionTestUtils
{
	static FUpdateNodeBase* GetNodeFromConnector(FUpdateConnector& Connector) { return Connector.UpdateNode; }
};
