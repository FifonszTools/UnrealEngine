// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Macros: nested expansion, loops caught by branchmap validation, and '#robomerge[OTHERBOT] X'
// written in one bot's branch for a branch that bot's merges only reach through another bot.
// Real branchmaps, a real ubergraph, the real description parser and processOtherBotTargets;
// forwarded lines are fed to the next node's parser the way edgebot writes them.
//
// Topology (bots monitoring the same stream share an ubergraph node):
//
//   REL:  Release -> Dev -> Main,  Release -> Hotfix -> Main,  Release -> Side (dead end)
//   DEV:  Main -> Feature, Main -> __FeatureAll__ (uniqueBranch, displayName 'FeatureAll')
//   EXT:  Main -> Downstream
//   FAR:  Downstream -> FarNode    (reached from REL only through EXT)

import { ContextualLogger } from '../common/logger'
import { Branch, MergeAction } from './branch-interfaces'
import { BranchDefs } from './branchdefs'
import { BranchGraph } from './branchgraph'
import { addBranchGraph, Graph, GraphAPI } from './graph'
import { RoboArgs } from './roboargs'
import { botMacrosFromBranchmaps, botMacrosOf, combineMacros, computeTargets, DescriptionParser, findCrossBotMacroCycles,
	parseDescription, processOtherBotTargets, selfTargetErrors } from './targets'

const colors = require('colors')
colors.enable()
colors.setTheme(require('colors/themes/generic-logging.js'))

type BotText = {name: string, config: object}

const relBot = (extra: object = {}): BotText => ({name: 'REL', config: {
	macros: {
		// same name as a DEV macro
		'FeatureAll': ['#robomerge[REL] Side'],
		// a line naming another bot's macro
		'ViaDev': ['#robomerge[DEV] FeatureAll']
	},
	branches: [
		{name: 'Release', rootPath: '//Test/Release/...', flowsTo: ['Dev', 'Hotfix', 'Side']},
		{name: 'Dev', rootPath: '//Test/Dev/...', flowsTo: ['Release', 'Main']},
		{name: 'Hotfix', rootPath: '//Test/Hotfix/...', flowsTo: ['Main']},
		{name: 'Main', rootPath: '//Test/Main/...', flowsTo: ['Dev']},
		{name: 'Side', rootPath: '//Test/Side/...'}
	],
	...extra
}})

const devBot = (macros: object = {
		'FeatureAll': ['#robomerge[DEV] __FeatureAll__', '#robomerge[DEV] -Feature'],
		'-FeatureAll': ['#robomerge[DEV] -__FeatureAll__', '#robomerge[DEV] -Feature'],
		'OnlyPlain': ['#robomerge[DEV] __FeatureAll__'],
		'Stale': ['#robomerge[DEV] NoSuchNode'],
		'Nested': ['#robomerge[DEV] OnlyPlain'],
		'NestedBare': ['#robomerge OnlyPlain'],
		'NestedAlias': ['#robomerge[DEVALIAS] Nested'],
		'Outward': ['#robomerge OnlyPlain', '#robomerge[FAR] FarMacro'],
		'NotMine': ['#robomerge[REL] FeatureAll']
	}): BotText => ({name: 'DEV', config: {
	aliases: ['devalias'],
	macros,
	branchNamesToIgnore: ['RetiredNode'],
	branches: [
		{name: 'Main', rootPath: '//Test/Main/...', flowsTo: ['Feature', '__FeatureAll__'],
			macros: {'NodeOnly': ['#robomerge[DEV] __FeatureAll__']}},
		{name: 'Feature', rootPath: '//Test/Feature/...', aliases: ['Feat'], flowsTo: ['Main']},
		{name: '__FeatureAll__', displayName: 'FeatureAll', rootPath: '//Test/Feature/...', uniqueBranch: true,
			flowsTo: ['Main']}
	]
}})

const extBot = (): BotText => ({name: 'EXT', config: {
	branches: [
		{name: 'Main', rootPath: '//Test/Main/...', flowsTo: ['Downstream']},
		{name: 'Downstream', rootPath: '//Test/Downstream/...'}
	]
}})

const farBot = (): BotText => ({name: 'FAR', config: {
	macros: {'FarMacro': ['#robomerge[FAR] FarNode']},
	branches: [
		{name: 'Downstream', rootPath: '//Test/Downstream/...', flowsTo: ['FarNode']},
		{name: 'FarNode', rootPath: '//Test/FarNode/...'}
	]
}})

async function buildUbergraph(logger: ContextualLogger, bots: BotText[]) {
	const graph = new Graph
	const branchGraphs = new Map<string, BranchGraph>()
	for (const bot of bots) {
		const parsed = await BranchDefs.parseAndValidate(logger, JSON.stringify(bot.config))
		if (!parsed.branchGraphDef) {
			throw new Error(`test branchmap for ${bot.name} did not validate: ${parsed.validationErrors.join('; ')}`)
		}
		const branchGraph = new BranchGraph(bot.name)
		branchGraph.config = parsed.config
		branchGraph._initFromBranchDefInternal(parsed.branchGraphDef)
		for (const branch of branchGraph.branches) {
			// addBranchGraph only checks that a nodebot exists
			(branch as any).bot = {}
		}
		addBranchGraph(graph, branchGraph)
		branchGraphs.set(bot.name, branchGraph)
	}
	return {ubergraph: new GraphAPI(graph), branchGraphs}
}

type World = Awaited<ReturnType<typeof buildUbergraph>>

function branchOf(world: World, bot: string, name: string): Branch {
	const branch = world.branchGraphs.get(bot)!.getBranch(name)
	if (!branch) {
		throw new Error(`no ${bot}:${name}`)
	}
	return branch
}

/** Parse as `bot` would; with `node`, using that node's macros over the bot's, as nodebot does. */
function parse(logger: ContextualLogger, world: World, bot: string, description: string, node?: string,
		isDefaultBot = true): DescriptionParser {
	const branchGraph = world.branchGraphs.get(bot)!
	const macros = combineMacros(node ? branchOf(world, bot, node).macros : undefined, branchGraph.config.macros)
	return parseDescription(description, {
		isDefaultBot,
		graphBotName: bot,
		cl: 1001,
		aliasesUpper: branchGraph.config.aliases.map(s => s.toUpperCase()),
		macros,
		logger
	})
}

type HopResult = {actions: MergeAction[], errors: string[]}

/** One node's handling of a description: parse it, take `targets` as this bot's own merges,
 *  then let processOtherBotTargets hang other bots' commands on them. */
function hop(logger: ContextualLogger, world: World, bot: string, node: string, description: string,
		targets: string[], skips: string[] = []): HopResult {
	const parsed = parse(logger, world, bot, description)
	const action = (name: string, mergeMode: 'normal' | 'skip'): MergeAction =>
		({branch: branchOf(world, bot, name), mergeMode, furtherMerges: [], flags: new Set<string>()})
	const actions = [...targets.map(t => action(t, 'normal')), ...skips.map(t => action(t, 'skip'))]
	const errors: string[] = []
	processOtherBotTargets(parsed, branchOf(world, bot, node), world.ubergraph, actions, errors)
	return {actions, errors}
}

/** The other-bot lines edgebot writes into the merge to `target` (edgebot.ts, _mergeCl). */
function forwardedLines(result: HopResult, target: string) {
	const action = result.actions.find(a => a.branch.upperName === target.toUpperCase())
	return (action ? action.furtherMerges : [])
		.filter(fm => fm.otherBot)
		.map(fm => `#ROBOMERGE[${fm.otherBot}]: ${fm.branchName}`)
}

export async function runTests(parentLogger: ContextualLogger) {
	const logger = parentLogger.createChild('Macros')

	let fails = 0
	let assertions = 0
	let testName = ''
	const assert = (b: boolean, msg: string, details: string[] = []) => {
		if (!b) {
			logger.error(`"${testName}" failed: ${colors.error(msg)}\n` + details.map(s => `\t${s}\n`).join(''))
			++fails
		}
		++assertions
	}
	const assertEq = <T>(actual: T, expected: T, msg: string) => {
		const a = JSON.stringify(actual), e = JSON.stringify(expected)
		assert(a === e, msg, [`expected: ${e}`, `actual:   ${a}`])
	}

	// one test's exception is that test's failure, not the end of the suite
	const check = async (name: string, body: () => void | Promise<void>) => {
		testName = name
		try {
			await body()
		}
		catch (err) {
			assert(false, `threw: ${err instanceof Error ? err.stack : err}`)
		}
	}

	// ignoreUnknownTargetsFor reads RoboArgs
	const savedArgs = (RoboArgs as any)._args
	;(RoboArgs as any)._args = {...(savedArgs || {}), ignoreUnknownTargets: false}

	try {
		const world = await buildUbergraph(logger, [relBot(), devBot(), extBot(), farBot()])
		const fromRelease = (description: string) =>
			hop(logger, world, 'REL', 'Release', description, ['Dev', 'Hotfix', 'Side'])
		const featureAllLine = ['#ROBOMERGE[DEV]: FeatureAll']

		// ---------------- a macro for another bot ----------------

		await check('a macro for another bot is passed on, as written, along every merge into that bot', async () => {
			const r = fromRelease('Fix\n#robomerge[DEV] FeatureAll')
			assertEq(r.errors, [], 'no errors')
			assertEq(forwardedLines(r, 'Dev'), featureAllLine, 'Dev leads into DEV')
			assertEq(forwardedLines(r, 'Hotfix'), featureAllLine, 'so does Hotfix')
			assertEq(forwardedLines(r, 'Side'), [], 'Side does not')
		})

		await check('a macro goes along the same merges as a node name of that bot', async () => {
			const byName = fromRelease('#robomerge[DEV] __FeatureAll__')
			const byMacro = fromRelease('#robomerge[DEV] FeatureAll')
			const carriers = (r: HopResult) => r.actions.filter(a => a.furtherMerges.length > 0).map(a => a.branch.name)
			assertEq(carriers(byName), ['Dev', 'Hotfix'], 'a node name goes along Dev and Hotfix')
			assertEq(carriers(byMacro), carriers(byName), 'same first hops')
		})

		await check('the macro survives every hop and the named bot expands it', async () => {
			const atRelease = fromRelease('Fix\n#robomerge[DEV] FeatureAll')
			const atDev = hop(logger, world, 'REL', 'Dev', forwardedLines(atRelease, 'Dev').join('\n'), ['Main'])
			assertEq(atDev.errors, [], 'no errors at Dev')
			assertEq(forwardedLines(atDev, 'Main'), featureAllLine, 'Dev passes it on to Main')

			const atMain = parse(logger, world, 'DEV', forwardedLines(atDev, 'Main').join('\n'))
			assertEq(atMain.errors, [], 'no errors at DEV:Main')
			assertEq(atMain.arguments, ['__FeatureAll__', '-Feature'], 'DEV expands it into its own targets')
			assertEq(atMain.expandedMacros, ['FeatureAll'], 'as a macro, the same as a direct submission')
		})

		await check('a bot reached only through a third bot gets its macro', async () => {
			const atRelease = fromRelease('#robomerge[FAR] FarMacro')
			assertEq(atRelease.errors, [], 'no errors at Release')
			assertEq(forwardedLines(atRelease, 'Dev'), ['#ROBOMERGE[FAR]: FarMacro'], 'Release passes it on')

			const atDev = hop(logger, world, 'REL', 'Dev', forwardedLines(atRelease, 'Dev').join('\n'), ['Main'])
			assertEq(forwardedLines(atDev, 'Main'), ['#ROBOMERGE[FAR]: FarMacro'], 'Dev passes it on')

			// EXT reads the same change at Main and is the bot whose merges lead to FAR
			const atExt = hop(logger, world, 'EXT', 'Main', forwardedLines(atDev, 'Main').join('\n'), ['Downstream'])
			assertEq(atExt.errors, [], 'no errors at EXT:Main')
			assertEq(forwardedLines(atExt, 'Downstream'), ['#ROBOMERGE[FAR]: FarMacro'], 'EXT passes it on')

			const atFar = parse(logger, world, 'FAR', forwardedLines(atExt, 'Downstream').join('\n'))
			assertEq(atFar.arguments, ['FarNode'], 'FAR expands it')
		})

		// ---------------- macros of the bot reading the line ----------------

		await check('a line for another bot is not expanded with the reading bot\'s macro of the same name', async () => {
			const parsed = parse(logger, world, 'REL', '#robomerge[DEV] FeatureAll')
			assertEq(parsed.arguments, [], 'nothing for REL')
			assertEq(parsed.expandedMacros, [], 'REL\'s FeatureAll not used')
			assertEq(parsed.otherBotArguments, [{bot: 'DEV', param: 'FeatureAll'}], 'left for DEV')

			// nor at a later hop, where the forwarded line is read again
			const atDev = hop(logger, world, 'REL', 'Dev', '#ROBOMERGE[devalias]: FeatureAll', ['Main'])
			assertEq(forwardedLines(atDev, 'Main'), featureAllLine, 'still DEV\'s macro')
		})

		await check('lines for the reading bot still use its own macros', async () => {
			for (const line of ['#robomerge FeatureAll', '#robomerge[REL] FeatureAll', '#robomerge[ALL] FeatureAll']) {
				const parsed = parse(logger, world, 'REL', line)
				assertEq(parsed.arguments, ['Side'], `${line} expands REL's macro`)
			}
		})

		await check('a macro line naming another bot\'s macro reaches that bot', async () => {
			const r = fromRelease('#robomerge ViaDev')
			assertEq(r.errors, [], 'no errors')
			assertEq(forwardedLines(r, 'Dev'), featureAllLine, 'DEV\'s macro passed on')
		})

		// ---------------- nested macros ----------------

		await check('a macro naming another macro of the same bot expands that too', async () => {
			for (const macro of ['Nested', 'NestedBare', 'NestedAlias']) {
				const parsed = parse(logger, world, 'DEV', `#robomerge ${macro}`)
				assertEq(parsed.errors, [], `${macro}: no errors`)
				assertEq(parsed.arguments, ['__FeatureAll__'], `${macro}: expanded all the way`)
				assertEq(parsed.expandedMacros, [macro], `${macro}: recorded as the macro that was written`)
			}
		})

		await check('a nested macro sent from another bot is expanded all the way on arrival', async () => {
			const r = fromRelease('#robomerge[DEV] NestedAlias')
			assertEq(forwardedLines(r, 'Dev'), ['#ROBOMERGE[DEV]: NestedAlias'], 'passed on as written')
			assertEq(parse(logger, world, 'DEV', forwardedLines(r, 'Dev').join('\n')).arguments,
				['__FeatureAll__'], 'DEV expands every level')
		})

		await check('inside a macro, a line for another bot is left for that bot', async () => {
			const outward = parse(logger, world, 'DEV', '#robomerge Outward')
			assertEq(outward.arguments, ['__FeatureAll__'], 'own part expanded')
			assertEq(outward.otherBotArguments, [{bot: 'FAR', param: 'FarMacro'}], 'FAR\'s macro left to FAR')

			const notMine = parse(logger, world, 'DEV', '#robomerge NotMine')
			assertEq(notMine.arguments, [], 'DEV\'s own FeatureAll not used')
			assertEq(notMine.otherBotArguments, [{bot: 'REL', param: 'FeatureAll'}], 'left for REL')
		})

		await check('a macro reached twice through different macros is expanded both times', async () => {
			const parsed = parseDescription('#robomerge A', {isDefaultBot: true, graphBotName: 'X', cl: 1, aliasesUpper: [],
				macros: combineMacros(undefined, {'a': ['#robomerge B', '#robomerge C'], 'b': ['#robomerge C'], 'c': ['#robomerge Dev']}), logger})
			assertEq(parsed.errors, [], 'not a loop')
			assertEq(parsed.arguments, ['Dev', 'Dev'], 'once through B, once directly')
		})

		await check('bare lines inside macros on a bot that is not the default bot', async () => {
			// a bare macro name is expanded on any bot, at any depth; a bare target is not taken
			const nested = parse(logger, world, 'DEV', '#robomerge NestedBare', undefined, false)
			assertEq(nested.arguments, ['__FeatureAll__'], 'NestedBare -> OnlyPlain -> [DEV] __FeatureAll__')
			const bareTarget = parseDescription('#robomerge M', {isDefaultBot: false, graphBotName: 'X', cl: 1, aliasesUpper: [],
				macros: combineMacros(undefined, {'m': ['#robomerge Dev']}), logger})
			assertEq(bareTarget.arguments, [], 'bare Dev left to the default bot')
			assert(bareTarget.hasDefaultBotDirective, 'and noted as such')
		})

		await check('names a plain object answers to can be macro names in a branchmap', async () => {
			const validated = await BranchDefs.parseAndValidate(logger, JSON.stringify({
				macros: {'toString': ['#robomerge Dev'], 'constructor': ['#robomerge Dev']},
				branches: [
					{name: 'Main', rootPath: '//Proto/Main/...', flowsTo: ['Dev'], macros: {'hasOwnProperty': ['#robomerge Dev']}},
					{name: 'Dev', rootPath: '//Proto/Dev/...'}
				]
			}), false, 'PROTO')
			assertEq(validated.validationErrors, [], 'valid')
			const macros = combineMacros(validated.branchGraphDef!.branches[0].macros, validated.config.macros)
			for (const name of ['toString', 'constructor', 'hasOwnProperty']) {
				const parsed = parseDescription(`#robomerge ${name}`, {isDefaultBot: true, graphBotName: 'PROTO', cl: 1,
					aliasesUpper: [], macros, logger})
				assertEq(parsed.arguments, ['Dev'], `${name} expands`)
			}
		})

		await check('a flag named after a built-in is an unknown flag', async () => {
			const info: any = {author: 'someone'}
			const result = computeTargets(branchOf(world, 'DEV', 'Main'), world.ubergraph, 1, info, ['__FeatureAll__', '#constructor', '#__proto__'], [], logger)
			assertEq(result ? [...result[1]] : null, [], 'no flags set')
		})

		await check('a prefix in front of a macro name is rejected by the bot that owns the macro', async () => {
			const info: any = {author: 'someone'}
			const parsed = parse(logger, world, 'DEV', '#robomerge -OnlyPlain', 'Main')
			computeTargets(branchOf(world, 'DEV', 'Main'), world.ubergraph, 1, info, parsed.arguments, [], logger)
			assert((info.errors || []).length > 0, 'an error, which is why the bot passing it on reports it first',
				[JSON.stringify(info.errors)])
		})

		// ---------------- macro loops ----------------

		const validate = (macros: object, nodeMacros?: object, botname: string | null = 'LOOPBOT') =>
			BranchDefs.parseAndValidate(logger, JSON.stringify({
				aliases: ['loopalias'],
				macros,
				branches: [
					{name: 'Main', rootPath: '//Loop/Main/...', flowsTo: ['Dev'], ...(nodeMacros ? {macros: nodeMacros} : {})},
					{name: 'Dev', rootPath: '//Loop/Dev/...'}
				]
			}), false, botname || undefined)
		const loopErrors = (result: {validationErrors: string[]}) => result.validationErrors.filter(e => e.startsWith('Macro loop'))

		await check('validation reports a macro loop once', async () => {
			const result = await validate({'A': ['#robomerge B'], 'B': ['#robomerge Dev', '#robomerge A']})
			assert(!result.branchGraphDef, 'branchmap rejected')
			assertEq(loopErrors(result), ['Macro loop: a -> b -> a'], 'one loop, one error')
		})

		await check('a macro naming itself is the branch of that name, not a loop', async () => {
			assertEq(loopErrors(await validate({'Dev': ['#robomerge Dev']})), [], 'bare line')
			assertEq(loopErrors(await validate({'Dev': ['#robomerge[loopalias] Dev', '#robomerge -Main']})), [], 'own bot by alias')
			assertEq(loopErrors(await validate({}, {'Dev': ['#robomerge Dev']})), [], 'node macro')
		})

		await check('a loop through a macro that names itself is still reported', async () => {
			assertEq(loopErrors(await validate({'A': ['#robomerge B'], 'B': ['#robomerge B', '#robomerge A']})),
				['Macro loop: a -> b -> a'], 'B naming itself is fine, B naming A is the loop')
		})

		await check('a macro leading into a loop is not reported as part of it', async () => {
			const result = await validate({'A': ['#robomerge B'], 'B': ['#robomerge C'], 'C': ['#robomerge B']})
			assertEq(loopErrors(result), ['Macro loop: b -> c -> b'], 'only b and c')
		})

		await check('validation follows lines naming the bot by name, alias or ALL', async () => {
			for (const bot of ['LOOPBOT', 'loopalias', 'ALL']) {
				const result = await validate({'A': [`#robomerge[${bot}] B`], 'B': [`#robomerge[${bot}] A`]})
				assertEq(loopErrors(result), ['Macro loop: a -> b -> a'], `[${bot}]`)
			}
		})

		await check('without the bot name, lines naming the bot by name are not followed', async () => {
			const result = await validate({'A': ['#robomerge[LOOPBOT] B'], 'B': ['#robomerge[LOOPBOT] A']}, undefined, null)
			assertEq(loopErrors(result), [], 'why every caller passes it')
		})

		await check('validation finds a loop that only exists on one node', async () => {
			// Main's own B replaces the bot's harmless B
			const result = await validate({'A': ['#robomerge B'], 'B': ['#robomerge Dev']}, {'B': ['#robomerge A']})
			assertEq(loopErrors(result), ['Macro loop: a -> b -> a (on node Main)'], 'names the node')
		})

		await check('a loop made only of one node\'s macros', async () => {
			const result = await validate({}, {'A': ['#robomerge B'], 'B': ['#robomerge A']})
			assertEq(loopErrors(result), ['Macro loop: a -> b -> a (on node Main)'], 'names the node')
		})

		await check('a bot-wide loop is reported once, not again for each node', async () => {
			const result = await validate({'A': ['#robomerge B'], 'B': ['#robomerge A']}, {'Other': ['#robomerge Dev']})
			assertEq(loopErrors(result), ['Macro loop: a -> b -> a'], 'once')
		})

		await check('malformed node macros are validation errors, not exceptions', async () => {
			for (const nodeMacros of [{'X': 5}, {'X': {}}, {'X': [1]}, ['#robomerge Dev'], 'macros']) {
				const result = await validate({}, nodeMacros as object)
				assertEq(result.validationErrors, ["'Main'.macros must map each macro name to a list of lines"], JSON.stringify(nodeMacros))
			}
			const badLine = await validate({}, {'X': ['not a directive']})
			assertEq(badLine.validationErrors.length, 1, 'a node macro line that is not a directive')
		})

		await check('malformed bot macros are validation errors, not exceptions', async () => {
			for (const macros of [null, ['#robomerge Dev'], {'X': [1]}]) {
				const result = await validate(macros as object)
				assert(result.validationErrors.length > 0, JSON.stringify(macros))
			}
		})

		await check('checking a deeply shared, loop-free macro table stays quick', async () => {
			// each macro names the next twice: expanding m0 would give 2^24 lines
			const macros: {[name: string]: string[]} = {'m24': ['#robomerge Dev']}
			for (let i = 0; i < 24; ++i) {
				macros[`m${i}`] = [`#robomerge m${i + 1}`, `#robomerge m${i + 1}`]
			}
			const started = Date.now()
			const result = await validate(macros, macros)
			assertEq(result.validationErrors, [], 'valid')
			assert(Date.now() - started < 2000, `took ${Date.now() - started}ms`)
		})

		await check('a line for another bot is not a loop, even with the same macro name', async () => {
			const result = await validate({'A': ['#robomerge[OTHER] A']})
			assertEq(result.validationErrors, [], 'valid')
		})

		await check('nesting without a loop is valid', async () => {
			const result = await validate({'A': ['#robomerge B', '#robomerge C'], 'B': ['#robomerge C'], 'C': ['#robomerge Dev']})
			assertEq(result.validationErrors, [], 'valid: C reached twice is not a loop')
		})

		// ---------------- macro loops between bots (checked at reload and startup) ----------------

		const bot = (botname: string, macros: object, nodes: object[] = [], aliases: string[] = []) =>
			botMacrosOf(botname, aliases, macros as any, nodes.map(macros => ({macros: macros as any})))

		await check('two bots whose macros name each other loop', async () => {
			assertEq(findCrossBotMacroCycles([
				bot('X', {'a': ['#robomerge[X] P', '#robomerge[Y] B']}),
				bot('Y', {'b': ['#robomerge[Y] Q', '#robomerge[X] A']})
			]), ['Macros pass changes between bots in a loop: X:a -> Y:b -> X:a'], 'reported once')
		})

		await check('a loop through aliases, a bare line, and a node-level macro', async () => {
			const cycles = findCrossBotMacroCycles([
				bot('X', {'a': ['#robomerge A2'], 'a2': ['#robomerge[YALIAS] B']}),
				bot('Y', {}, [{'B': ['#robomerge[XALIAS] A']}], ['YALIAS'])
			].map((b, i) => i === 0 ? {...b, aliases: ['XALIAS']} : b))
			assertEq(cycles.length, 1, 'found')
			assert(cycles[0].includes('X:a2 -> Y:b'), 'through the node macro', cycles)
		})

		await check('a chain between bots that does not come back is not a loop', async () => {
			assertEq(findCrossBotMacroCycles([
				bot('X', {'a': ['#robomerge[Y] B']}),
				bot('Y', {'b': ['#robomerge[Z] C']}),
				bot('Z', {'c': ['#robomerge[Z] Node']})
			]), [], 'none')
		})

		await check('a loop within one bot is left to that bot\'s validation', async () => {
			assertEq(findCrossBotMacroCycles([bot('X', {'a': ['#robomerge B'], 'b': ['#robomerge A']})]), [], 'not reported here')
		})

		await check('only whole macro names count, as the target bot looks them up', async () => {
			assertEq(findCrossBotMacroCycles([
				bot('X', {'a': ['#robomerge[Y] B']}),
				bot('Y', {'b': ['#robomerge[X] -A']})
			]), [], '-A is not macro a')
			assertEq(findCrossBotMacroCycles([
				bot('X', {'-a': ['#robomerge[Y] B']}),
				bot('Y', {'b': ['#robomerge[X] -A']})
			]).length, 1, 'but a macro named -a is')
		})

		await check('preview finds a loop only when every branchmap in it is part of the change', async () => {
			// preview passes only the branchmaps in the previewed change
			const x = ['x.branchmap.json', JSON.stringify({macros: {'A': ['#robomerge[Y] B']}, branches: []})] as [string, string]
			const y = ['y.branchmap.json', JSON.stringify({macros: {'B': ['#robomerge[X] A']}, branches: []})] as [string, string]
			assertEq(findCrossBotMacroCycles(botMacrosFromBranchmaps(new Map([x, y]))),
				['Macros pass changes between bots in a loop: X:a -> Y:b -> X:a'], 'both in the change')
			assertEq(findCrossBotMacroCycles(botMacrosFromBranchmaps(new Map([x]))), [],
				'only one in the change: left to reload, which sees every branchmap')
		})

		await check('other bots\' macros are read from their branchmap text', async () => {
			const parsed = botMacrosFromBranchmaps(new Map([
				['other.branchmap.json', '\uFEFF' + JSON.stringify({alias: 'oth', aliases: ['o2'], macros: {'M': ['#robomerge N']},
					branches: [{name: 'N', macros: {'NodeM': ['#robomerge N']}}]})],
				['broken.branchmap.json', '{ not json']
			]))
			assertEq(parsed.length, 1, 'the unparseable file is left out')
			assertEq(parsed[0].botname, 'OTHER', 'bot name from the file name')
			assertEq(parsed[0].aliases, ['oth', 'o2'], 'alias and aliases')
			assertEq(parsed[0].tables.map(t => Object.keys(t)), [['m'], ['nodem']], 'bot and node macros, lowercased')
		})

		await check('the parser stops at a loop in an unvalidated macro table instead of hanging', async () => {
			const parsed = parseDescription('#robomerge A', {isDefaultBot: true, graphBotName: 'X', cl: 1,
				aliasesUpper: [], macros: {'a': ['#robomerge B'], 'b': ['#robomerge A']}, logger})
			assertEq(parsed.errors, ["Macro 'A' expands into itself: A -> B -> A"], 'reported')
		})

		await check('a macro naming itself sends the change to the branch of that name', async () => {
			const macros = {'ue6-main': ['#robomerge[X] UE6-Main', '#robomerge -Other'], 'ue6': ['#robomerge[X] UE6-Main']}
			for (const line of ['#robomerge UE6-Main', '#robomerge ue6-main', '#robomerge[X] UE6-Main', '#robomerge UE6']) {
				const parsed = parseDescription(line, {isDefaultBot: true, graphBotName: 'X', cl: 1, aliasesUpper: [], macros, logger})
				assertEq(parsed.errors, [], `${line}: no errors`)
				assertEq(parsed.arguments, ['UE6-Main', '-Other'], `${line}: the branch`)
			}

			// a bot that isn't the default still acts on an untagged line through its macro (the bare
			// '-Other' in the macro is dropped, as any bare line is for a bot that isn't the default)
			const parsed = parseDescription('#robomerge UE6', {isDefaultBot: false, graphBotName: 'X', cl: 1, aliasesUpper: [], macros, logger})
			assertEq(parsed.errors, [], 'not the default bot: no errors')
			assertEq(parsed.arguments, ['UE6-Main'], 'not the default bot: the branch')
		})

		await check('a macro naming itself is not a loop between bots, the same name on another bot is', async () => {
			assertEq(findCrossBotMacroCycles([
				bot('X', {'ue6-main': ['#robomerge[Y] UE6-Main']}),
				bot('Y', {'ue6-main': ['#robomerge[Y] UE6-Main']})
			]), [], 'X passes it to Y, Y means its branch')
			assertEq(findCrossBotMacroCycles([
				bot('X', {'a': ['#robomerge[Y] B']}),
				bot('Y', {'b': ['#robomerge[Y] B', '#robomerge[X] A']})
			]), ['Macros pass changes between bots in a loop: X:a -> Y:b -> X:a'], 'a real loop alongside it is still reported')
			assertEq(findCrossBotMacroCycles([
				bot('X', {'a': ['#robomerge[Y] A']}),
				bot('Y', {'a': ['#robomerge[X] A']})
			]), ['Macros pass changes between bots in a loop: X:a -> Y:a -> X:a'], 'the same name on another bot is that bot\'s macro')
		})

		// ---------------- the macro is the target bot's business ----------------

		await check('what the macro contains is not checked by the bot passing it on', async () => {
			const r = fromRelease('#robomerge[DEV] Stale')
			assertEq(r.errors, [], 'no errors here; DEV reports its own broken macro')
			assertEq(forwardedLines(r, 'Dev'), ['#ROBOMERGE[DEV]: Stale'], 'passed on')
		})

		await check('a macro defined only on one of the target bot\'s nodes is passed on', async () => {
			const r = fromRelease('#robomerge[DEV] NodeOnly')
			assertEq(r.errors, [], 'no errors here')
			assertEq(forwardedLines(r, 'Dev'), ['#ROBOMERGE[DEV]: NodeOnly'], 'passed on')

			const lines = forwardedLines(r, 'Dev').join('\n')
			assertEq(parse(logger, world, 'DEV', lines, 'Main').arguments, ['__FeatureAll__'],
				'the node that defines it expands it')
			assertEq(parse(logger, world, 'DEV', lines, 'Feature').arguments, ['NodeOnly'],
				'a node without it takes it as a branch name, and DEV reports that to the author')
		})

		// ---------------- prefixes: part of a macro's name, never applied to a macro ----------------

		await check('a bot\'s own parser: a macro name may start with a prefix', async () => {
			const parsed = parse(logger, world, 'DEV', '#robomerge -FeatureAll')
			assertEq(parsed.expandedMacros, ['-FeatureAll'], 'the macro named -FeatureAll')
			assertEq(parsed.arguments, ['-__FeatureAll__', '-Feature'], 'its prefixed lines kept as written')
		})

		await check('a bot\'s own parser: a prefix in front of a macro name is not that macro', async () => {
			const parsed = parse(logger, world, 'DEV', '#robomerge -OnlyPlain')
			assertEq(parsed.expandedMacros, [], 'OnlyPlain not expanded')
			assertEq(parsed.arguments, ['-OnlyPlain'], 'left as a skip of a branch called OnlyPlain')
		})

		await check('a macro whose name starts with a prefix is passed on to another bot', async () => {
			const r = fromRelease('#robomerge[DEV] -FeatureAll')
			assertEq(r.errors, [], 'no errors')
			assertEq(forwardedLines(r, 'Dev'), ['#ROBOMERGE[DEV]: -FeatureAll'], 'passed on')
			assertEq(parse(logger, world, 'DEV', forwardedLines(r, 'Dev').join('\n')).arguments,
				['-__FeatureAll__', '-Feature'], 'DEV expands it')
		})

		await check('a prefix in front of another bot\'s macro is an error on the author\'s change', async () => {
			const r = fromRelease('#robomerge[DEV] -OnlyPlain')
			assertEq(r.errors, ["Branch 'OnlyPlain' not found in DEV"], 'reported here, not where DEV reads it')
			assertEq(forwardedLines(r, 'Dev'), [], 'not passed on')
		})

		await check('macro lookup ignores case and accepts the bot\'s alias', async () => {
			const r = fromRelease('#robomerge[DEVALIAS] featureall')
			assertEq(r.errors, [], 'no errors')
			assertEq(forwardedLines(r, 'Dev'), ['#ROBOMERGE[DEV]: featureall'], 'passed on as written')
			assertEq(parse(logger, world, 'DEV', forwardedLines(r, 'Dev').join('\n')).arguments,
				['__FeatureAll__', '-Feature'], 'DEV expands it')
		})

		await check('a macro and a node name for the same bot go on one line', async () => {
			const r = fromRelease('#robomerge[DEV] FeatureAll\n#robomerge[DEV] Feat')
			assertEq(r.errors, [], 'no errors')
			assertEq(forwardedLines(r, 'Dev'), ['#ROBOMERGE[DEV]: FeatureAll Feat'], 'one line')
		})

		// ---------------- routing ----------------

		await check('a skipped merge does not carry the macro', async () => {
			const r = hop(logger, world, 'REL', 'Release', '#robomerge[DEV] FeatureAll', ['Hotfix', 'Side'], ['Dev'])
			assertEq(r.errors, [], 'no errors')
			assertEq(forwardedLines(r, 'Dev'), [], 'skipped')
			assertEq(forwardedLines(r, 'Hotfix'), featureAllLine, 'Hotfix still does')
		})

		await check('no merge into the bot: nothing passed on, as for a node name with no route', async () => {
			const r = hop(logger, world, 'REL', 'Release', '#robomerge[DEV] FeatureAll', ['Side'])
			assertEq(r.errors, [], 'no errors')
			assertEq(forwardedLines(r, 'Side'), [], 'nothing')
		})

		await check('read where the bot already is, the macro is not sent back round', async () => {
			// REL:Main and DEV:Main are one ubergraph node: DEV reads the same change itself
			const r = hop(logger, world, 'REL', 'Main', '#robomerge[DEV] FeatureAll', ['Dev'])
			assertEq(r.errors, [], 'no errors')
			assertEq(forwardedLines(r, 'Dev'), [], 'not sent up through Dev')
		})

		// ---------------- names that are not macros: unchanged ----------------

		await check('node names and aliases are passed on unchanged', async () => {
			const r = fromRelease('#robomerge[DEV] __FeatureAll__ -Feature Feat')
			assertEq(r.errors, [], 'no errors')
			assertEq(forwardedLines(r, 'Dev'), ['#ROBOMERGE[DEV]: __FeatureAll__ -Feature Feat'], 'passed on')
		})

		await check('an unknown name is still an error', async () => {
			const r = fromRelease('#robomerge[DEV] NoSuchThing')
			assertEq(r.errors, ["Branch 'NoSuchThing' not found in DEV"], 'error')
		})

		await check('a displayName is not a name: without the macro it is an error', async () => {
			const noMacro = await buildUbergraph(logger, [relBot(), devBot({}), extBot(), farBot()])
			const r = hop(logger, noMacro, 'REL', 'Release', '#robomerge[DEV] FeatureAll', ['Dev'])
			assertEq(r.errors, ["Branch 'FeatureAll' not found in DEV"], 'error')
		})

		await check('branchNamesToIgnore and ignoreUnknownTargets still apply', async () => {
			assertEq(fromRelease('#robomerge[DEV] RetiredNode').errors, [], 'ignored name')
			const lenient = await buildUbergraph(logger, [relBot({ignoreUnknownTargets: true}), devBot(), extBot(), farBot()])
			const r = hop(logger, lenient, 'REL', 'Release', '#robomerge[DEV] NoSuchThing', ['Dev'])
			assertEq(r.errors, [], 'ignoreUnknownTargets')
		})

		// ---------------- names that a plain object answers to ----------------

		for (const name of ['constructor', 'toString', 'valueOf', 'hasOwnProperty', '__proto__']) {
			testName = `'${name}' is not a macro`
			try {
				const r = fromRelease(`#robomerge[DEV] ${name}`)
				assertEq(r.errors, [`Branch '${name}' not found in DEV`], 'an unknown name, not a crash')

				const own = parse(logger, world, 'DEV', `#robomerge ${name}`)
				assertEq(own.expandedMacros, [], 'the bot\'s own parser does not take it for a macro')
				assertEq(own.arguments, [name], 'it is just a target name')
			}
			catch (err) {
				assert(false, `threw: ${err}`)
			}
		}

		// ---------------- skip, null or manual of the branch the change is in ----------------

		const selfErrors = (node: string, description: string) =>
			selfTargetErrors(branchOf(world, 'DEV', node), parse(logger, world, 'DEV', description, node).writtenArguments)

		await check('a written skip, null or manual of its own branch is an error', async () => {
			for (const arg of ['-Feature', '!Feat', '~feature']) {
				assertEq(selfErrors('Feature', `#robomerge ${arg}`), [`'${arg}' names Feature, the branch this change is in. ` +
					`To keep a change from merging anywhere, use '#robomerge ignore'`], arg)
			}
		})

		await check('where ignore is disabled, the self-skip error names the skips that keep the change in its branch', async () => {
			const flowBot: BotText = {name: 'FLOW', config: {branches: [
				{name: 'Rel-1', rootPath: '//Flow/Rel-1/...', disallowDeadend: true,
					flowsTo: ['Rel-0', 'Rel-2', 'Side'], forceFlowTo: ['Rel-2', 'Side']},
				{name: 'Rel-0', rootPath: '//Flow/Rel-0/...', disallowDeadend: true},
				{name: 'Rel-2', rootPath: '//Flow/Rel-2/...'},
				{name: '__Side__', displayName: 'Side', rootPath: '//Flow/Side/...', aliases: ['Side']}
			]}}
			const flowWorld = await buildUbergraph(logger, [flowBot])
			const flowErrors = (node: string) => selfTargetErrors(branchOf(flowWorld, 'FLOW', node),
				parse(logger, flowWorld, 'FLOW', `#robomerge -${node}`, node).writtenArguments)
			const errors = flowErrors('Rel-1')
			assertEq(errors, [`'-Rel-1' names Rel-1, the branch this change is in. ` +
				`To keep a change from merging anywhere, skip each branch it flows to, one per line: '#robomerge -Rel-2', '#robomerge -Side'`], 'skips')
			assert(!errors.join().toLowerCase().includes('ignore'), 'no ignore where it is disabled')
			assertEq(flowErrors('Rel-0'), [`'-Rel-0' names Rel-0, the branch this change is in. ` +
				`Nothing merges out of Rel-0 automatically: remove the command`], 'no automatic flow')
		})

		await check('a plain name of its own branch, or a skip of another, is not an error', async () => {
			assertEq(selfErrors('Feature', '#robomerge Feature'), [], 'plain name')
			assertEq(selfErrors('Feature', '#robomerge -Main'), [], 'another branch')
		})

		await check('a macro that skips the branch the change is in is not an error', async () => {
			assertEq(parse(logger, world, 'DEV', '#robomerge -FeatureAll', 'Feature').arguments,
				['-__FeatureAll__', '-Feature'], 'expands to a skip of Feature')
			assertEq(selfErrors('Feature', '#robomerge -FeatureAll'), [], 'from a macro')
		})

		// ---------------- a node sharing its stream with another node ----------------

		// Main -> Staging -> Dev; Staging -> __MainAuto__ -> Side, __MainAuto__ a uniqueBranch in Main's stream
		const sameStreamBot = (mainOptions: object = {}, autoOptions: object = {}): BotText => ({name: 'SAME', config: {
			isDefaultBot: true,
			macros: {'ToDev': ['#robomerge[SAME] Dev']},
			branches: [
				{name: 'Main', rootPath: '//Same/Main/...', flowsTo: ['Staging'], ...mainOptions},
				{name: '__MainAuto__', rootPath: '//Same/Main/...', uniqueBranch: true, flowsTo: ['Side'], ...autoOptions},
				{name: 'Side', rootPath: '//Same/Side/...'},
				{name: 'Staging', rootPath: '//Same/Staging/...', flowsTo: ['Dev', 'Main', '__MainAuto__']},
				{name: 'Dev', rootPath: '//Same/Dev/...', aliases: ['DevAlias'], flowsTo: ['Staging']},
				{name: 'Island', rootPath: '//Same/Island/...'}
			]
		}})
		const sameStream = await buildUbergraph(logger, [sameStreamBot()])
		// as parseChangeTargets does: a reconsider's typed commands are not passed as seen by other nodes
		const targetsFrom = (world: World, node: string, description: string, typedByUser = false) => {
			const branch = branchOf(world, 'SAME', node)
			const parsed = parse(logger, world, 'SAME', description, node, branch.isDefaultBot)
			const info: any = {}
			const result = computeTargets(branch, world.ubergraph, 1, info, parsed.arguments, [], logger, null,
				typedByUser ? [] : parsed.writtenArguments)
			return {errors: info.errors || [], merges: (result ? result[0] : []).map(a =>
				[a.branch.name, ...a.furtherMerges.map(fm => fm.branchName)].join('>'))}
		}
		const devUnreachable = [`Branch 'Dev' is not reachable from '__MainAuto__'`]

		await check('a target only another node in the stream reaches is left to that node', async () => {
			assertEq(targetsFrom(sameStream, '__MainAuto__', '#robomerge Dev'), {errors: [], merges: []}, 'no error, no merge')
			assertEq(targetsFrom(sameStream, 'Main', '#robomerge Dev'), {errors: [], merges: ['Staging>Dev']}, 'Main merges it')
			assertEq(targetsFrom(sameStream, '__MainAuto__', '#robomerge !devalias').errors, [], 'a null merge, by alias')
		})

		await check('the targets this node reaches are still merged alongside', async () => {
			assertEq(targetsFrom(sameStream, '__MainAuto__', '#robomerge Dev, Side'), {errors: [], merges: ['Side']}, 'Side still merged')
		})

		await check('a target no node in the stream reaches is still an error', async () => {
			const expected = (from: string) => [`Branch 'Island' is not reachable from '${from}'`]
			assertEq(targetsFrom(sameStream, '__MainAuto__', '#robomerge Dev, Island').errors, expected('__MainAuto__'), 'from the autoflow node')
			assertEq(targetsFrom(sameStream, 'Main', '#robomerge Island').errors, expected('Main'), 'from Main')
		})

		await check('a target from this node\'s macro or typed into a reconsider is not left to another node', async () => {
			assertEq(targetsFrom(sameStream, '__MainAuto__', '#robomerge ToDev').errors, devUnreachable, 'macro')
			assertEq(targetsFrom(sameStream, '__MainAuto__', '#robomerge Dev', true).errors, devUnreachable, 'reconsider')
		})

		await check('a node that would not act on the command does not take the target', async () => {
			const notDefault = await buildUbergraph(logger, [sameStreamBot({isDefaultBot: false}, {isDefaultBot: true})])
			assertEq(targetsFrom(notDefault, '__MainAuto__', '#robomerge Dev').errors, devUnreachable, 'Main does not read untagged commands')
			const ignoring = await buildUbergraph(logger, [sameStreamBot({branchNamesToIgnore: ['devalias']})])
			assertEq(targetsFrom(ignoring, '__MainAuto__', '#robomerge DevAlias').errors, devUnreachable, 'Main ignores the name')
			assertEq(targetsFrom(ignoring, '__MainAuto__', '#robomerge Dev').errors, [], 'but not another name for it')
			const subpath = await buildUbergraph(logger, [sameStreamBot({}, {rootPath: '//Same/Main/Sub/...'})])
			assertEq(targetsFrom(subpath, '__MainAuto__', '#robomerge Dev').errors, devUnreachable, 'Main watches a different path')
		})

		await check('a default node takes the target from a non-default one', async () => {
			const autoNotDefault = await buildUbergraph(logger, [sameStreamBot({isDefaultBot: true}, {isDefaultBot: false})])
			assertEq(targetsFrom(autoNotDefault, '__MainAuto__', '#robomerge[SAME] Dev').errors, [], 'no error')
		})

		// ---------------- on-demand edges ----------------

		// R1 -> Old and OldBeta -> NewBeta are on demand; R1 -> Old -> OldBeta -> NewBeta -> Dev -> Main
		// is shorter than the automatic R1 -> R2 -> R3 -> R4 -> NewBeta -> Dev -> Main; Main -> Side is on demand
		const trainBot: BotText = {name: 'TRAIN', config: {
			isDefaultBot: true,
			branches: [
				{name: 'Old', rootPath: '//Train/Old/...', flowsTo: ['OldBeta', 'R1'], forceFlowTo: ['OldBeta', 'R1']},
				{name: 'OldBeta', rootPath: '//Train/OldBeta/...', flowsTo: ['Old', 'NewBeta']},
				{name: 'R1', rootPath: '//Train/R1/...', flowsTo: ['Old', 'R2'], forceFlowTo: ['R2']},
				{name: 'R2', rootPath: '//Train/R2/...', flowsTo: ['R1', 'R3'], forceFlowTo: ['R3']},
				{name: 'R3', rootPath: '//Train/R3/...', flowsTo: ['R2', 'R4'], forceFlowTo: ['R4']},
				{name: 'R4', rootPath: '//Train/R4/...', flowsTo: ['R3', 'NewBeta'], forceFlowTo: ['NewBeta']},
				{name: 'NewBeta', rootPath: '//Train/NewBeta/...', flowsTo: ['R4', 'Dev'], forceFlowTo: ['Dev']},
				{name: 'Dev', rootPath: '//Train/Dev/...', flowsTo: ['NewBeta', 'Main'], forceFlowTo: ['Main']},
				{name: 'Main', rootPath: '//Train/Main/...', flowsTo: ['Dev', 'Side']},
				{name: 'Side', rootPath: '//Train/Side/...'}
			]
		}}
		const train = await buildUbergraph(logger, [trainBot])
		const trainTargets = (node: string, description: string) => {
			const branch = branchOf(train, 'TRAIN', node)
			const parsed = parse(logger, train, 'TRAIN', description, node, true)
			const info: any = {}
			const result = computeTargets(branch, train.ubergraph, 1, info, parsed.arguments, branch.forceFlowTo, logger, null,
				parsed.writtenArguments)
			return {errors: info.errors || [], merges: (result ? result[0] : []).map(a =>
				[a.branch.name, ...a.furtherMerges.map(fm => fm.branchName)].join('>'))}
		}
		const automaticToMain = 'R2>R3>R4>NewBeta>Dev>Main'

		await check('a manual merge goes the way the change flows anyway, not over an on-demand edge', async () => {
			assertEq(trainTargets('R1', '#robomerge ~Main'), {errors: [], merges: [automaticToMain]}, '~Main')
			assertEq(trainTargets('R1', '#robomerge !Main'), {errors: [], merges: [automaticToMain]}, '!Main')
		})

		await check('a named target prefers automatic edges to a shorter on-demand route', async () => {
			assertEq(trainTargets('R1', '#robomerge Main'), {errors: [], merges: [automaticToMain]}, 'Main')
			assertEq(trainTargets('R1', '#robomerge Old'), {errors: [], merges: ['R2', 'Old']}, 'Old is still merged on demand')
		})

		await check('a manual or null merge may cross the on-demand edge into the branch it names', async () => {
			assertEq(trainTargets('R1', '#robomerge ~Old'), {errors: [], merges: ['R2', 'Old']}, 'from the source')
			assertEq(trainTargets('OldBeta', '#robomerge !Old'), {errors: [], merges: ['Old']}, 'with no automatic flow')
			assertEq(trainTargets('R1', '#robomerge ~Side'), {errors: [], merges: [automaticToMain + '>Side']}, 'where the change flows to')
		})

		await check('a manual or null merge past an on-demand edge into another branch is a syntax error', async () => {
			const onDemandError = (command: string, from: string, name: string) => [`'${command}': ~ and ! only cross ` +
				`an on-demand merge into the branch they name, and a change in '${from}' only reaches '${name}' through ` +
				`on-demand merges into other branches first. Name the branch it should merge to on the way, ` +
				`e.g. '#robomerge <branch> ${command}'`]
			assertEq(trainTargets('R1', '#robomerge !OldBeta').errors, onDemandError('!OldBeta', 'R1', 'OldBeta'), 'R1 -> Old -> OldBeta')
			assertEq(trainTargets('OldBeta', '#robomerge ~Main').errors, onDemandError('~Main', 'OldBeta', 'Main'), 'no automatic flow')
			assertEq(trainTargets('R1', '#robomerge -R2 ~Main').errors, onDemandError('~Main', 'R1', 'Main'), 'a skip blocks the automatic route')
		})

		await check('a manual merge past a named on-demand target is allowed', async () => {
			assertEq(trainTargets('OldBeta', '#robomerge NewBeta ~Main'), {errors: [], merges: ['NewBeta>Dev>Main']}, 'named NewBeta')
			assertEq(trainTargets('R1', '#robomerge Old ~OldBeta'), {errors: [], merges: ['R2', 'Old>OldBeta']}, 'named Old')
		})

		await check('a skip still does not route the change', async () => {
			assertEq(trainTargets('R1', '#robomerge -OldBeta').errors, [], 'skip of a branch the change does not reach')
		})

		// ---------------- a stream whose incoming and outgoing edges are on different nodes ----------------

		// Main -> __In__ (forced), Main -> __InAll__; Out -> Main, Out -> Next (forced). All three of
		// __In__, __InAll__ and Out watch the whole of //Split/Perf, so any merge into it is seen by Out.
		const splitBot = (inOptions: object = {}, outOptions: object = {}, extraBranches: object[] = []): BotText => ({name: 'SPLIT', config: {
			isDefaultBot: true,
			branches: [
				{name: 'Main', rootPath: '//Split/Main/...', flowsTo: ['__In__', '__InAll__'], forceFlowTo: ['__In__']},
				{name: 'Out', rootPath: '//Split/Perf/...', flowsTo: ['Main', 'Next'], forceFlowTo: ['Next'], ...outOptions},
				{name: '__In__', rootPath: '//Split/Perf/...', uniqueBranch: true, isDefaultBot: false, ...inOptions},
				{name: '__InAll__', rootPath: '//Split/Perf/...', uniqueBranch: true, isDefaultBot: false},
				{name: 'Next', rootPath: '//Split/Next/...'},
				...extraBranches
			]
		}})
		const split = await buildUbergraph(logger, [splitBot()])
		const modePrefix: {[mode: string]: string} = {skip: '-', null: '!', manual: '~'}
		const mode = (m: string) => modePrefix[m] || ''
		// as targetsFrom, with the node's forced targets as defaults
		const botTargets = (world: World, bot: string, node: string, description: string, typedByUser = false) => {
			const branch = branchOf(world, bot, node)
			const parsed = parse(logger, world, bot, description, node, branch.isDefaultBot)
			const info: any = {}
			const result = computeTargets(branch, world.ubergraph, 1, info, parsed.arguments, branch.forceFlowTo, logger, null,
				typedByUser ? [] : parsed.writtenArguments)
			return {errors: info.errors || [], merges: (result ? result[0] : []).map(a =>
				[mode(a.mergeMode) + a.branch.name, ...a.furtherMerges.map(fm => mode(fm.mergeMode) + fm.branchName)].join('>'))}
		}
		const splitTargets = (world: World, node: string, description: string, typedByUser = false) =>
			botTargets(world, 'SPLIT', node, description, typedByUser)

		await check('a merge mode for a branch past the stream is carried by the merge into it', async () => {
			assertEq(splitTargets(split, 'Main', '#robomerge[SPLIT] -Next'), {errors: [], merges: ['__In__>-Next']}, 'skip')
			assertEq(splitTargets(split, 'Main', '#robomerge[SPLIT] !Next'), {errors: [], merges: ['__In__>!Next']}, 'null')
			assertEq(splitTargets(split, 'Main', '#robomerge[SPLIT] ~Next'), {errors: [], merges: ['__In__>~Next']}, 'manual')
			assertEq(splitTargets(split, 'Main', '#robomerge[SPLIT] Next'), {errors: [], merges: ['__In__>Next']}, 'plain')
		})

		await check('the node with the outgoing edge acts on the carried mode; the others leave it to that node', async () => {
			const carried = '#ROBOMERGE[SPLIT]: !Next'
			assertEq(splitTargets(split, 'Out', carried), {errors: [], merges: ['!Next']}, 'Out null merges')
			assertEq(splitTargets(split, '__In__', carried), {errors: [], merges: []}, '__In__ leaves it')
			assertEq(splitTargets(split, '__InAll__', carried), {errors: [], merges: []}, '__InAll__ leaves it')
		})

		await check('only nodes watching the same path as the merge are followed', async () => {
			const subpath = await buildUbergraph(logger, [splitBot({rootPath: '//Split/Perf/Sub/...'})])
			assertEq(splitTargets(subpath, 'Main', '#robomerge[SPLIT] Next'), {errors: [], merges: ['__In__', '__InAll__>Next']},
				'reached through the node watching the whole stream instead')
			// known gap: Out does see a merge into the subpath, but only exact root paths are matched
			assertEq(splitTargets(subpath, 'Main', '#robomerge[SPLIT] -Next'), {errors: [], merges: ['__In__']}, 'skip not carried')
		})

		await check('a route found without the other nodes in a stream is kept', async () => {
			assertEq(targetsFrom(sameStream, 'Staging', '#robomerge Side'), {errors: [], merges: ['__MainAuto__>Side']}, 'not via Main')
		})

		await check('a route does not go on from the source\'s own stream', async () => {
			const withSide = await buildUbergraph(logger, [splitBot({}, {}, [
				{name: '__Side__', rootPath: '//Split/Perf/...', uniqueBranch: true, flowsTo: ['Side']},
				{name: 'Side', rootPath: '//Split/Side/...'}
			])])
			assertEq(splitTargets(withSide, 'Out', '#robomerge[SPLIT] Side'), {errors: [], merges: ['Next']}, 'left to __Side__')
			assertEq(splitTargets(withSide, 'Out', '#robomerge[SPLIT] Side', true).errors, [`Branch 'Side' is not reachable from 'Out'`],
				'not back through Main and __In__')
		})

		await check('a null merge past another node in a stream is routed back through the node the change lands on', async () => {
			// Src -> A, Src -> Q on demand; Q -> B, S -> X -> H forced; A, B and S share a path
			const hold = await buildUbergraph(logger, [{name: 'HOLD', config: {
				isDefaultBot: true,
				branches: [
					{name: 'Src', rootPath: '//Hold/Src/...', flowsTo: ['A', 'Q']},
					{name: 'Q', rootPath: '//Hold/Q/...', flowsTo: ['B'], forceFlowTo: ['B']},
					{name: 'A', rootPath: '//Hold/Shared/...', uniqueBranch: true},
					{name: 'B', rootPath: '//Hold/Shared/...', uniqueBranch: true},
					{name: 'S', rootPath: '//Hold/Shared/...', uniqueBranch: true, flowsTo: ['X'], forceFlowTo: ['X']},
					{name: 'X', rootPath: '//Hold/X/...', flowsTo: ['H'], forceFlowTo: ['H']},
					{name: 'H', rootPath: '//Hold/H/...'}
				]
			}}])
			assertEq(botTargets(hold, 'HOLD', 'Src', '#robomerge B !H'), {errors: [], merges: ['Q>B>X>!H']}, 'through B')
			assertEq(botTargets(hold, 'HOLD', 'Src', '#robomerge X !H'), {errors: [], merges: ['A>X>!H']}, 'through A')
		})

		await check('a node takes a target it reaches through more than one stream', async () => {
			// Main -> __In__ forced; Out -> Mid; __MidOut__ -> Far; __In__ and Out share a path, Mid and __MidOut__ another
			const hopBot = (outOptions: object = {}): BotText => ({name: 'HOP', config: {
				isDefaultBot: true,
				branches: [
					{name: 'Main', rootPath: '//Hop/Main/...', flowsTo: ['__In__'], forceFlowTo: ['__In__']},
					{name: '__In__', rootPath: '//Hop/Perf/...', uniqueBranch: true},
					{name: 'Out', rootPath: '//Hop/Perf/...', flowsTo: ['Mid'], ...outOptions},
					{name: 'Mid', rootPath: '//Hop/Mid/...'},
					{name: '__MidOut__', rootPath: '//Hop/Mid/...', uniqueBranch: true, flowsTo: ['Far']},
					{name: 'Far', rootPath: '//Hop/Far/...'},
					{name: 'Island', rootPath: '//Hop/Island/...'}
				]
			}})
			const hop = await buildUbergraph(logger, [hopBot()])
			assertEq(botTargets(hop, 'HOP', 'Main', '#robomerge Far'), {errors: [], merges: ['__In__>Mid>Far']}, 'planned at Main')
			assertEq(botTargets(hop, 'HOP', '__In__', '#ROBOMERGE[HOP]: Far'), {errors: [], merges: []}, 'left to Out on landing')
			assertEq(botTargets(hop, 'HOP', 'Out', '#ROBOMERGE[HOP]: Far'), {errors: [], merges: ['Mid>Far']}, 'merged by Out')
			assertEq(botTargets(hop, 'HOP', 'Main', '#robomerge Mid ~Far'), {errors: [], merges: ['__In__>Mid>~Far']}, 'manual, planned at Main')
			assertEq(botTargets(hop, 'HOP', '__In__', '#ROBOMERGE[HOP]: Mid !Far'), {errors: [], merges: []},
				'null, left to Out on landing along with the merge it follows')
			assertEq(botTargets(hop, 'HOP', '__In__', '#ROBOMERGE[HOP]: Far, Island').errors,
				[`Branch 'Far' is not reachable from '__In__'`, `Branch 'Island' is not reachable from '__In__'`],
				'Out errors on Island too, so merges neither')
			const outIgnoresIsland = await buildUbergraph(logger, [hopBot({branchNamesToIgnore: ['Island']})])
			assertEq(botTargets(outIgnoresIsland, 'HOP', '__In__', '#ROBOMERGE[HOP]: Far, Island').errors,
				[`Branch 'Island' is not reachable from '__In__'`], 'Far left to Out, Island still an error')
		})

		await check('a target is not handed to a node in the stream that would hand it back', async () => {
			// A -> X -> T; B -> M forced; __MOut__ -> T; A and B share a path, M and __MOut__ another
			const back = await buildUbergraph(logger, [{name: 'BACK', config: {
				isDefaultBot: true,
				branches: [
					{name: 'A', rootPath: '//Back/Perf/...', flowsTo: ['X']},
					{name: 'B', rootPath: '//Back/Perf/...', uniqueBranch: true, flowsTo: ['M'], forceFlowTo: ['M']},
					{name: 'X', rootPath: '//Back/X/...', flowsTo: ['T']},
					{name: 'M', rootPath: '//Back/M/...'},
					{name: '__MOut__', rootPath: '//Back/M/...', uniqueBranch: true, flowsTo: ['T']},
					{name: 'T', rootPath: '//Back/T/...'}
				]
			}}])
			// B leaves T to A, whose flow reaches it, so A reports it rather than leaving it to B
			assertEq(botTargets(back, 'BACK', 'B', '#robomerge -X T'), {errors: [], merges: ['M']}, 'B leaves it to A')
			assertEq(botTargets(back, 'BACK', 'A', '#robomerge -X T').errors, [`Branch 'T' is not reachable from 'A'`], 'A reports it')
		})

		await check('a target is only left to a node in the stream that merges it with its own targets', async () => {
			// A -> Y -> FB and B -> Z -> FA on demand; A forces FA, B forces FB; Y2 -> T and Z2 -> T forced;
			// A and B share a path, as do Y and Y2, and Z and Z2
			const cross = await buildUbergraph(logger, [{name: 'CROSS', config: {
				isDefaultBot: true,
				branches: [
					{name: 'A', rootPath: '//Cross/Perf/...', flowsTo: ['FA', 'Y'], forceFlowTo: ['FA']},
					{name: 'B', rootPath: '//Cross/Perf/...', uniqueBranch: true, flowsTo: ['FB', 'Z'], forceFlowTo: ['FB']},
					{name: 'Y', rootPath: '//Cross/Y/...', flowsTo: ['FB']},
					{name: 'Y2', rootPath: '//Cross/Y/...', uniqueBranch: true, flowsTo: ['T'], forceFlowTo: ['T']},
					{name: 'Z', rootPath: '//Cross/Z/...', flowsTo: ['FA']},
					{name: 'Z2', rootPath: '//Cross/Z/...', uniqueBranch: true, flowsTo: ['T'], forceFlowTo: ['T']},
					{name: 'FA', rootPath: '//Cross/FA/...'},
					{name: 'FB', rootPath: '//Cross/FB/...'},
					{name: 'T', rootPath: '//Cross/T/...'}
				]
			}}])
			assertEq(botTargets(cross, 'CROSS', 'A', '#robomerge !T').errors, [`Branch 'T' is not reachable from 'A'`], 'A reports it')
			assertEq(botTargets(cross, 'CROSS', 'B', '#robomerge !T').errors, [`Branch 'T' is not reachable from 'B'`], 'B reports it')
		})

		await check('each of two nodes in a stream that reach a target through another stream merges it', async () => {
			// A -> M and B -> M; __MOut__ -> Far; A and B share a path, M and __MOut__ another
			const sym = await buildUbergraph(logger, [{name: 'SYM', config: {
				isDefaultBot: true,
				branches: [
					{name: 'A', rootPath: '//Sym/Perf/...', flowsTo: ['M']},
					{name: 'B', rootPath: '//Sym/Perf/...', uniqueBranch: true, flowsTo: ['M']},
					{name: 'M', rootPath: '//Sym/M/...'},
					{name: '__MOut__', rootPath: '//Sym/M/...', uniqueBranch: true, flowsTo: ['Far']},
					{name: 'Far', rootPath: '//Sym/Far/...'}
				]
			}}])
			assertEq(botTargets(sym, 'SYM', 'A', '#robomerge Far'), {errors: [], merges: ['M>Far']}, 'A')
			assertEq(botTargets(sym, 'SYM', 'B', '#robomerge Far'), {errors: [], merges: ['M>Far']}, 'B')
		})

		await check('a route only goes on from a node that would act on the change', async () => {
			const outNotDefault = await buildUbergraph(logger, [splitBot({isDefaultBot: true}, {isDefaultBot: false})])
			assertEq(splitTargets(outNotDefault, 'Main', '#robomerge[SPLIT] Next'), {errors: [], merges: ['__In__', '__InAll__>Next']},
				'not through the default node')
			assertEq(splitTargets(outNotDefault, '__InAll__', '#ROBOMERGE[SPLIT]: Next'), {errors: [], merges: []}, 'left to Out on landing')
			assertEq(splitTargets(outNotDefault, '__In__', '#ROBOMERGE[SPLIT]: Next').errors, [`Branch 'Next' is not reachable from '__In__'`],
				'not left to Out from the default node')
			assertEq(splitTargets(outNotDefault, 'Main', '#robomerge[SPLIT] !Next').errors, [`Branch 'Next' is not reachable from 'Main'`],
				'a null merge has no automatic route')
			assertEq(splitTargets(outNotDefault, 'Main', '#robomerge[SPLIT] -Next'), {errors: [], merges: ['__In__>-Next']},
				'forced flow from a node that does not read untagged commands is still skipped')
			const outIgnores = await buildUbergraph(logger, [splitBot({}, {branchNamesToIgnore: ['Next']})])
			assertEq(splitTargets(outIgnores, 'Main', '#robomerge[SPLIT] Next').errors, [`Branch 'Next' is not reachable from 'Main'`],
				'Out ignores the name')
		})
	}
	catch (err) {
		assert(false, `suite threw: ${err instanceof Error ? err.stack : err}`)
	}
	finally {
		(RoboArgs as any)._args = savedArgs
	}

	if (fails === 0) {
		logger.info(colors.info(`Macro tests succeeded (${assertions} assertions)`))
	}
	return fails
}
