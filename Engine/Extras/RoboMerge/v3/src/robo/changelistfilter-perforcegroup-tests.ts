// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The perforcegroup changelist filter matches a user against a P4 group's Owners/Users entries,
// following Subgroups. RoboMerge lowercases the users it checks, while P4 keeps a user's own
// case (e.g. Some.User), so names are matched without case.

import { ContextualLogger } from '../common/logger'
import { PerforceGroupFilter } from './changelistfilters/perforcegroup'

const colors = require('colors')
colors.enable()
colors.setTheme(require('colors/themes/generic-logging.js'))

const GROUPS: {[name: string]: any[]} = {
	'Leads': [{ Owners: 'Lead.Person' }, { Users: 'Some.User' }, { Subgroups: 'Contractors' }],
	'Contractors': [{ Users: 'contractor.one' }]
}

function makeCtx() {
	return {
		p4: { getGroup: async (name: string) => [{ entries: GROUPS[name] || [] }] },
		logger: new ContextualLogger('PerforceGroupTest')
	} as any
}

export async function runTests(parentLogger: ContextualLogger) {
	const logger = parentLogger.createChild('PerforceGroupFilter')

	let fails = 0
	let assertions = 0
	let testName = ''
	const assert = (cond: boolean, msg: string) => {
		if (!cond) {
			logger.error(`"${testName}" failed: ${colors.error(msg)}`)
			++fails
		}
		++assertions
	}

	const ctx = makeCtx()
	const member = (user: string, memberType: string) => PerforceGroupFilter.isMember(user, ['Leads', memberType], ctx)

	testName = 'names are matched without case'
	{
		assert(await member('some.user', 'users') === 'member', 'some.user matches Some.User')
		assert(await member('SOME.USER', 'any') === 'member', 'SOME.USER matches Some.User')
		assert(await member('lead.person', 'owners') === 'member', 'lead.person matches owner Lead.Person')
		assert(await member('Contractor.One', 'users') === 'member', 'Contractor.One matches in a subgroup')
	}

	testName = 'the member type is honoured and non-members are not matched'
	{
		assert(await member('lead.person', 'users') === 'nonmember', 'an owner is not in users')
		assert(await member('some.user', 'owners') === 'nonmember', 'a user is not in owners')
		assert(await member('someone.else', 'any') === 'nonmember', 'someone.else is in neither')
	}

	if (fails === 0) {
		logger.info(`PerforceGroupFilter tests passed (${assertions} assertions)`)
	}
	else {
		logger.error(`PerforceGroupFilter tests: ${fails} failure(s) across ${assertions} assertions`)
	}
	return fails
}
