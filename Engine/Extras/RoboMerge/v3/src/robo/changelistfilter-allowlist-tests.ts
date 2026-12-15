// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The allowlist changelist filter reads an `allowlist=` key from a named section of an ini file in
// the depot. ini.parse nests a section on '.', so [Rel-1.9] comes back as
// config['Rel-1']['9']; a plain config[name] lookup never found it, and RoboMerge failed
// branchmap validation at startup. parseIniFlat keeps every section under its literal name.

import { ContextualLogger } from '../common/logger'
import { AllowListFilter, findIniSection, parseIniFlat } from './changelistfilters/allowlist'

const colors = require('colors')
colors.enable()
colors.setTheme(require('colors/themes/generic-logging.js'))

const INI_PATH = '//Proj/Main/allowlist.ini'
const EDGE_PATH = '//Proj/Main/edge_cases.ini'

// Release sections that share a dotted prefix, a hotfix section, a section without an allowlist,
// and a key above the first section header.
const SECTIONS = [
	'toplevel=not a section',
	'',
	'[plain]',
	'allowlist=alice, Bob ,carol',
	'',
	'[Rel-1.8]',
	'status=locked',
	'allowlist=dave',
	'',
	'[Rel-1.8-Hotfix]',
	'allowlist=erin',
	'',
	'[Rel-1.9]',
	'status=locked',
	'allowlist=frank,robomerge',
	'view=',
	' //Proj/Rel-1.9/...',
	'',
	'[escaped\\.dot]',
	'allowlist=grace',
	'',
	'[nolist]',
	'status=open',
	''
].join('\r\n')

// Section layouts ini.parse gets wrong when it nests sections, plus array keys.
const EDGE_CASES = [
	'list[]=1',
	'',
	// a longer name before its prefix: nesting overwrote [R.5.9.1] with [R.5.9]
	'[R.5.9.1]',
	'allowlist=heidi',
	'[R.5.9]',
	'allowlist=ivan',
	'',
	// a real parent section next to a dotted child
	'[Parent]',
	'allowlist=judy',
	'[Parent.Child]',
	'allowlist=mallory',
	'',
	// three levels, and dots mixed with escaped dots
	'[A.B.C]',
	'allowlist=niaj',
	'[X.Y\\.Z]',
	'allowlist=olivia',
	'',
	'[arrays]',
	'allowlist[]=peggy',
	''
].join('\n')

function makeCtx(files: {[path: string]: string}) {
	return {
		p4: { print: async (path: string) => files[path] || '' },
		logger: new ContextualLogger('AllowlistTest')
	} as any
}

export async function runTests(parentLogger: ContextualLogger) {
	const logger = parentLogger.createChild('AllowlistFilter')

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

	const ctx = makeCtx({[INI_PATH]: SECTIONS, [EDGE_PATH]: EDGE_CASES})
	const member = (user: string, section: string, path = INI_PATH) => AllowListFilter.isMember(user, [path, section], ctx)
	const validate = (section: string, isPreviewing: boolean, path = INI_PATH) =>
		AllowListFilter.validateParameters([path, section], ctx, isPreviewing)

	testName = 'an undotted section is found as before'
	{
		assert(await member('alice', 'plain') === 'member', 'alice is in [plain]')
		assert(await member('bob', 'plain') === 'member', 'names are trimmed and matched without case')
		assert(await member('zed', 'plain') === 'nonmember', 'zed is not in [plain]')
	}

	testName = 'a dotted section is found'
	{
		assert(await member('frank', 'Rel-1.9') === 'member', 'frank is in [Rel-1.9]')
		assert(await member('ROBOMERGE', 'Rel-1.9') === 'member', 'robomerge is in [Rel-1.9]')
		assert(await member('dave', 'Rel-1.8') === 'member', 'dave is in [Rel-1.8]')
		assert(await member('erin', 'Rel-1.8-Hotfix') === 'member', 'erin is in [Rel-1.8-Hotfix]')
	}

	testName = 'sections sharing a dotted prefix stay separate'
	{
		assert(await member('dave', 'Rel-1.9') === 'nonmember', '1.8 allowlist does not leak into 1.9')
		assert(await member('frank', 'Rel-1.8') === 'nonmember', '1.9 allowlist does not leak into 1.8')
		assert(await member('erin', 'Rel-1.8') === 'nonmember', 'hotfix allowlist does not leak into 1.8')
	}

	testName = 'an escaped dot is a literal dot'
	{
		assert(await member('grace', 'escaped.dot') === 'member', 'grace is in [escaped\\.dot]')
	}

	testName = 'a longer dotted name is not lost to its prefix'
	{
		assert(await member('heidi', 'R.5.9.1', EDGE_PATH) === 'member', 'heidi is in [R.5.9.1], which comes before [R.5.9]')
		assert(await member('ivan', 'R.5.9', EDGE_PATH) === 'member', 'ivan is in [R.5.9]')
		assert(await member('ivan', 'R.5.9.1', EDGE_PATH) === 'nonmember', '[R.5.9] does not leak into [R.5.9.1]')
		assert(await member('heidi', 'R.5.9', EDGE_PATH) === 'nonmember', '[R.5.9.1] does not leak into [R.5.9]')
	}

	testName = 'a parent section and its dotted child each read their own allowlist'
	{
		assert(await member('judy', 'Parent', EDGE_PATH) === 'member', 'judy is in [Parent]')
		assert(await member('mallory', 'Parent.Child', EDGE_PATH) === 'member', 'mallory is in [Parent.Child]')
		assert(await member('mallory', 'Parent', EDGE_PATH) === 'nonmember', 'child allowlist does not leak into parent')
		assert(await member('judy', 'Parent.Child', EDGE_PATH) === 'nonmember', 'parent allowlist does not leak into child')
	}

	testName = 'three-level names and mixed escaped dots'
	{
		assert(await member('niaj', 'A.B.C', EDGE_PATH) === 'member', 'niaj is in [A.B.C]')
		assert(await member('olivia', 'X.Y.Z', EDGE_PATH) === 'member', 'olivia is in [X.Y\\.Z]')
	}

	testName = 'every section keeps its literal name'
	{
		const config = parseIniFlat(SECTIONS)
		for (const name of ['plain', 'Rel-1.8', 'Rel-1.8-Hotfix', 'Rel-1.9', 'escaped.dot', 'nolist']) {
			assert(findIniSection(config, name) !== undefined, `[${name}] is found`)
		}
		assert((findIniSection(config, 'Rel-1.9') || {}).status === 'locked', 'other keys of a dotted section survive')
		assert(findIniSection(config, 'Rel-1') === undefined, 'a dotted prefix that is not itself a section is not found')
	}

	testName = 'things that are not sections are not found'
	{
		const config = parseIniFlat(SECTIONS)
		assert(findIniSection(config, 'toplevel') === undefined, 'a key above the first header is not a section')
		assert(findIniSection(config, 'plain.allowlist') === undefined, 'a key inside a section is not a section')
		assert(findIniSection(config, 'Rel-1.9.status') === undefined, 'a key inside a dotted section is not a section')
		assert(findIniSection(config, 'Rel-1.10') === undefined, 'a missing dotted section is not found')
		assert(findIniSection(config, 'missing') === undefined, 'a missing section is not found')
		assert(findIniSection(config, '') === undefined, 'an empty name is not found')
		assert(findIniSection(config, '.') === undefined, 'a lone dot is not found')
		const edge = parseIniFlat(EDGE_CASES)
		assert(findIniSection(edge, 'list') === undefined, 'a top-level array key is not a section')
	}

	testName = 'prototype names are not sections'
	{
		// ini.parse returns objects without a prototype; a plain object has one, so this is what
		// exercises the own-key check.
		const plainObject = {a: {allowlist: 'x'}}
		for (const name of ['constructor', 'toString', '__proto__', 'hasOwnProperty']) {
			assert(findIniSection(plainObject, name) === undefined, `prototype name '${name}' is not found on a plain object`)
			assert(findIniSection(parseIniFlat(SECTIONS), name) === undefined, `prototype name '${name}' is not found in parsed ini`)
		}
		assert(await member('alice', '__proto__') === 'nonmember', '__proto__ is not a section')
	}

	testName = 'membership of a missing or listless section is nonmember'
	{
		assert(await member('alice', 'missing') === 'nonmember', 'missing section')
		assert(await member('alice', 'Rel-1.10') === 'nonmember', 'missing dotted section')
		assert(await member('alice', 'nolist') === 'nonmember', 'section without allowlist')
		assert(await member('alice', 'toplevel') === 'nonmember', 'top-level key')
		assert(await member('peggy', 'arrays', EDGE_PATH) === 'nonmember', 'an array allowlist is not a comma list')
	}

	testName = 'validation at startup accepts a dotted section'
	{
		const [errors, warnings] = await validate('Rel-1.9', false)
		assert(errors.length === 0, `no errors, got ${JSON.stringify(errors)}`)
		assert(warnings.length === 0, `no warnings, got ${JSON.stringify(warnings)}`)
	}

	testName = 'validation in preview accepts a dotted section'
	{
		const [errors, warnings] = await validate('Rel-1.9', true)
		assert(errors.length === 0, `no errors, got ${JSON.stringify(errors)}`)
		assert(warnings.length === 0, `no warnings, got ${JSON.stringify(warnings)}`)
	}

	testName = 'validation of a missing section: error at startup, warning in preview'
	{
		const [errors, warnings] = await validate('Rel-1.10', false)
		assert(errors.length === 1 && errors[0].includes('[Rel-1.10] not found'), `startup error, got ${JSON.stringify(errors)}`)
		assert(warnings.length === 0, `no startup warnings, got ${JSON.stringify(warnings)}`)
		const [previewErrors, previewWarnings] = await validate('Rel-1.10', true)
		assert(previewErrors.length === 0, `no preview errors, got ${JSON.stringify(previewErrors)}`)
		assert(previewWarnings.length === 1 && previewWarnings[0].includes('not found'), `preview warning, got ${JSON.stringify(previewWarnings)}`)
	}

	testName = 'validation of a name that is not a section reports not found'
	{
		for (const name of ['plain.allowlist', 'toplevel', 'Rel-1']) {
			const [errors] = await validate(name, false)
			assert(errors.length === 1 && errors[0].includes('not found'), `'${name}': got ${JSON.stringify(errors)}`)
		}
	}

	testName = 'validation of a section without an allowlist warns'
	{
		const [errors, warnings] = await validate('nolist', false)
		assert(errors.length === 0, `no errors, got ${JSON.stringify(errors)}`)
		assert(warnings.length === 1 && warnings[0].includes('does not have allowlist'), `got ${JSON.stringify(warnings)}`)
	}

	testName = 'validation of a missing ini file'
	{
		const [errors] = await AllowListFilter.validateParameters(['//Proj/Main/nope.ini', 'plain'], ctx, false)
		assert(errors.length === 1 && errors[0].includes('does not exist'), `got ${JSON.stringify(errors)}`)
	}

	if (fails === 0) {
		logger.info(`AllowlistFilter tests passed (${assertions} assertions)`)
	}
	else {
		logger.error(`AllowlistFilter tests: ${fails} failure(s) across ${assertions} assertions`)
	}
	return fails
}
