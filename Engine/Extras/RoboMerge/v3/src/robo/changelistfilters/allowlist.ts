// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { ChangelistFilter, FilterContext, Membership, changelistFilters } from '../targets'
const ini = require('ini')

// ini.parse files each section under its literal name, then nests any name containing '.' under its
// prefix: [Rel-1.9] becomes config['Rel-1']['9'], and [R.5.9.1] is lost if [R.5.9]
// comes after it. Escaping the dots in section headers first keeps every section flat under its
// literal name. Dots that are already escaped are left alone.
export function parseIniFlat(text: string): any {
	return ini.parse(text.replace(/^\[([^\]]*)\](\s*)$/gm,
		(_line: string, name: string, rest: string) => `[${name.replace(/(?<!\\)\./g, '\\.')}]${rest}`))
}

// A section of a parseIniFlat result: own keys only, and only an object counts as a section, so a
// key above the first [section] header, an array key or a prototype name is not one.
export function findIniSection(config: any, name: string): any {
	if (!Object.prototype.hasOwnProperty.call(config, name)) {
		return undefined
	}
	const section = config[name]
	return section && typeof section === 'object' && !Array.isArray(section) ? section : undefined
}

// Authorized users come from an `allowlist=` key in a named section of an ini file stored in the depot.
// parameters[0] = depot path, parameters[1] = section name.
export class AllowListFilter extends ChangelistFilter {

	static {
		changelistFilters.set("allowlist", AllowListFilter)
	}

	static async isMember(user: string, parameters: string[], ctx: FilterContext): Promise<Membership> {
		const userLower = user.toLowerCase()
		const configFile = await ctx.p4.print(parameters[0])
		const config = parseIniFlat(configFile)
		const section = findIniSection(config, parameters[1])
		const found = !!(section && typeof section.allowlist === 'string' &&
			section.allowlist.split(',').some((name: string) => name.trim().toLowerCase() === userLower))
		return found ? 'member' : 'nonmember'
	}

	static notMemberMessage(user: string, parameters: string[]): string {
		return `${user} not in allowlist of [${parameters[1]}]`
	}

	static describe(parameters: string[]): string {
		return `users in the '${parameters[1]}' allowlist of ${parameters[0]}`
	}

	static async validateParameters(parameters: string[], ctx: FilterContext, isPreviewing: boolean): Promise<[string[],string[]]> {
		const errors: string[] = []
		const warnings: string[] = []
		const warnWhenPreviewing = (message: string) => {
			if (isPreviewing)
			{
				warnings.push(message)
			}
			else
			{
				errors.push(message)
			}
		}

		if (parameters.length != 2) {
			errors.push("Expected exactly 2 parameters: perforcePath, sectionName")
		}

		if (parameters.length > 0) {
			const configFile = await ctx.p4.print(parameters[0])
			if (configFile.length > 0) {
				try {
					const config = parseIniFlat(configFile)
					if (parameters.length > 1) {
						const section = findIniSection(config, parameters[1])
						if (section) {
							if (typeof section.allowlist !== 'string' || !section.allowlist) {
								warnings.push(`[${parameters[1]}] does not have allowlist in ${parameters[0]}`)
							}
						}
						else {
							warnWhenPreviewing(`[${parameters[1]}] not found in ${parameters[0]}`)
						}
					}
				}
				catch {
					errors.push(`Failed to parse ${parameters[0]}`)
				}
			}
			else {
				warnWhenPreviewing(`${parameters[0]} does not exist.`)
			}
		}

		return [errors, warnings]
	}

}
