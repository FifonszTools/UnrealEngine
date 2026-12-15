// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

class Info {
    constructor(id, tooltip, name, sources) {
        this.id = id;
        this.tooltip = tooltip;
        this.name = name;
        this.sources = sources;
        this.filteredEdges = new Set();
        this.forcedEdges = new Set();
        this.blockAssetDests = new Set();
        this.importance = 0;
    }
    update(branch, getId) {
        const edgeId = (alias) => branch.def.name + '->' + getId(alias);
        // should really do the same for block assets
        this.filteredEdges = new Set([...this.filteredEdges, ...branch.def.graphFilteredTargets.map(edgeId)]);
        this.forcedEdges = new Set([...this.forcedEdges, ...branch.def.forceFlowTo.map(edgeId)]);
        this.blockAssetDests = new Set([...this.blockAssetDests, 
            ...branch.def.blockAssetTargets.filter(([key,value]) => value == 'all').map(([key]) => edgeId(key))]);
    }
}

function decoratedAlias(bot, alias) {
    return bot + ':' + alias;
}
function aliasForBranch(branch) {
    return decoratedAlias(branch.bot, branch.def.upperName);
}

const EDGE_STYLES = {
    roboshelf: [['color', 'purple'], ['arrowhead', 'diamond']],
    forced: [],
    gated: [['color', 'darkorange']],
    onRequest: [['color', 'darkgray'], ['style', 'dashed']],
    blockAssets: [['color', 'darkgray'], ['style', 'dashed'], ['arrowhead', 'odiamond']]
};

class Graph {
    constructor(allBranches, options) {
        this.allBranches = allBranches;
        this.options = options;
        this.nodeLabels = new Map();
        this.links = [];
        this.aliases = new Map();
        this.allInfos = [];
        this.connectedNodes = new Set();
        this.branchList = [];
        // edge style keys actually emitted on this graph — used by the legend
        // to hide rows whose arrow type doesn't appear in the rendered dot.
        this.usedEdgeStyles = new Set();
    }
    
    singleBot(botName) {
        this.branchList = this.allBranches.filter(b => b.bot === botName);
        this.addNodesAndEdges(false);
        const title = this.options.aliases.length > 0 ? botName + ' (' + this.options.aliases.join(", ") + ')': botName
        const lines = this.makeGraph(title, botName + ' integration paths');
        return { lines, usedEdgeStyles: this.usedEdgeStyles };
    }

    allBots() {
        this.branchList = this.options.botsToShow
            ? this.allBranches.filter(b => this.options.botsToShow.indexOf(b.bot) >= 0)
            : this.allBranches;
        this.findSharedNodes();
        this.addNodesAndEdges(this.options.showGroups);

        let title = 'All bots';
        if (this.options.botsToShow)
        {
            title = `Bots: ${this.options.botsToShow.join(',')}`;
        }

        const lines = this.makeGraph(title, 'Flow including shared bots');
        const nodes = this.allInfos.map(({ id, name, tooltip, sources }) => ({ id, name, tooltip, bots: [...new Set(sources.map(b => b.bot))] }));
        return { lines, usedEdgeStyles: this.usedEdgeStyles, nodes };
    }
    isHidden(id) {
        return !!this.options.hiddenNodes && this.options.hiddenNodes.has(id);
    }

    addNodesAndEdges(grouped) {
        for (const branchStatus of this.branchList) {
            const botTitle = grouped
                                ? this.options.aliases && this.options.aliases.get(branchStatus.bot).length > 0
                                    ? branchStatus.bot + ' (' + this.options.aliases.get(branchStatus.bot).join(", ") + ')'
                                    : branchStatus.bot
                                : null;

            this.addBranch(branchStatus, grouped ? branchStatus.bot : null, botTitle);
        }
        for (const info of this.allInfos) {
            for (const sourceBranch of info.sources) {
                info.update(sourceBranch, this.getIdForBot(sourceBranch.bot));
            }
        }
        for (const branchStatus of this.branchList) {
            for (const flow of branchStatus.def.flowsTo) {
                this.addEdge(branchStatus, flow);
            }
        }
    }
    makeGraph(title, tooltip) {
        const lines = [
            'digraph robomerge {',
            'fontname="sans-serif"; labelloc=top; fontsize=16;',
            'edge [penwidth=2]; nodesep=.7; ranksep=1.2;',
            `label = "${title}";`,
            `tooltip="${tooltip}";`,
            `node [shape=box, style=filled, fontname="sans-serif", fillcolor=moccasin];`,
        ];
        const nodeGroups = [];
        for (const [groupName, v] of this.nodeLabels) {
            const nodeInfo = [];
            nodeGroups.push([groupName, nodeInfo]);
            for (const info of v) {
                const { id, tooltip, name, importance } = info;
                let factor = (Math.min(importance, 10) - 1) / 9;
                nodeInfo.push({
                    importance: factor,
                    marginX: (.2 * (1 - factor) + .4 * factor).toPrecision(1),
                    marginY: (.1 * (1 - factor) + .25 * factor).toPrecision(1),
                    fontSize: (14 * (1 - factor) + 20 * factor).toPrecision(2),
                    info: info
                });
            }
        }
        for (const [groupName, nodeInfo] of nodeGroups) {
            if (groupName !== 'nogroup') {
                lines.push(`subgraph cluster_${groupName} {
                            label="${nodeInfo[0].info.title}";
                        `);
            }
            for (const info of nodeInfo) {
                if (this.isHidden(info.info.id) || (this.options.hideDisconnected && !this.connectedNodes.has(info.info.id))) {
                    continue;
                }
                const attrs = [
                    ['label', `"${info.info.name}"`],
                    ['tooltip', `"${info.info.tooltip}"`],
                    ['margin', `"${info.marginX},${info.marginY}"`],
                    ['fontsize', info.fontSize],
                ];
                if (info.importance > .5) {
                    attrs.push(['style', '"filled,bold"']);
                }
                if (info.info.graphNodeColor) {
                    attrs.push(['fillcolor', `"${info.info.graphNodeColor}"`]);
                }
                const attrStrs = attrs.map(([key, value]) => `${key}=${value}`);
                lines.push(`${info.info.id} [${attrStrs.join(', ')}];`);
            }
            if (groupName !== 'nogroup') {
                lines.push('}');
            }
        }
        lines.push(...this.linkLines());
        lines.push('}');
        return lines;
    }
    // Where two branches flow both ways, only one direction sets the ranks: forced over
    // on-request, otherwise the one heading toward the group's most important node.
    // Two-way pairs with the same style are drawn as one edge with arrows at both ends.
    linkLines() {
        const neighbours = new Map();
        for (const link of this.links) {
            setDefault(neighbours, link.src, []).push(link.dst);
            setDefault(neighbours, link.dst, []).push(link.src);
        }
        const importance = new Map(this.allInfos.map(info => [info.id, info.importance]));
        const roots = [...neighbours.keys()].sort((a, b) => importance.get(b) - importance.get(a));
        const depth = new Map();
        for (const root of roots) {
            if (depth.has(root)) {
                continue;
            }
            depth.set(root, 0);
            const queue = [root];
            for (let i = 0; i < queue.length; ++i) {
                for (const next of neighbours.get(queue[i])) {
                    if (!depth.has(next)) {
                        depth.set(next, depth.get(queue[i]) + 1);
                        queue.push(next);
                    }
                }
            }
        }

        const byEnds = new Map(this.links.map(link => [link.src + '->' + link.dst, link]));
        const sameStyle = (a, b) => JSON.stringify(a.styles) === JSON.stringify(b.styles);
        const done = new Set();
        const lines = [];
        for (const link of this.links) {
            if (done.has(link)) {
                continue;
            }
            done.add(link);
            const reverse = link.src !== link.dst ? byEnds.get(link.dst + '->' + link.src) : null;
            if (!reverse || done.has(reverse)) {
                lines.push(this.linkLine(link.src, link.dst, link.styles, link.tooltip));
                continue;
            }
            done.add(reverse);
            const towardHub = (l) => depth.get(l.dst) < depth.get(l.src);
            const leads = link.isForced !== reverse.isForced ? link.isForced : towardHub(link) || !towardHub(reverse);
            const [ranked, other] = leads ? [link, reverse] : [reverse, link];
            if (sameStyle(link, reverse)) {
                const head = ranked.styles.find(([key]) => key === 'arrowhead');
                const styles = [...ranked.styles, ...(head ? [['arrowtail', head[1]]] : []), ['dir', 'both']];
                lines.push(this.linkLine(ranked.src, ranked.dst, styles, ranked.tooltip + '\n' + other.tooltip));
            }
            else {
                lines.push(this.linkLine(ranked.src, ranked.dst, ranked.styles, ranked.tooltip));
                lines.push(this.linkLine(other.src, other.dst, [...other.styles, ['constraint', 'false']], other.tooltip));
            }
        }
        return lines;
    }
    linkLine(src, dst, styles, tooltip) {
        const styleStrs = styles.map(([key, value]) => `${key}=${value}`);
        const suffix = styleStrs.length === 0 ? '' : ` [${styleStrs.join(', ')}]`;
        return `${src} -> ${dst}${suffix} [tooltip="${tooltip}"];`;
    }
    addBranch(branchStatus, group = null, title = null) {
        const branch = branchStatus.def;
        if (this.aliases.has(decoratedAlias(branchStatus.bot, branch.upperName)))
            return;
        let tooltip = `${branchStatus.bot} - ${branch.rootPath}`;
        if (branch.aliases && branch.aliases.length !== 0) {
            const displayAliases = branch.aliases.map(a => a === branch.upperName ? branchStatus.display_name : a);
            tooltip += ` (${displayAliases.join(', ')})`;
        }
        const info = new Info(`_${branchStatus.bot}_${branch.upperName.replace(/[^\w]+/g, '_')}`, tooltip, branchStatus.display_name, [branchStatus]);
        info.title = title
        this.allInfos.push(info);
        if (branch.config.graphNodeColor) {
            info.graphNodeColor = branch.config.graphNodeColor;
        }
        if (branch.upperName === 'MAIN') {
            // special case branches named Main
            info.importance = 10;
        }
        // note: branch.upperName is always in branch.aliases
        for (const alias of branch.aliases) {
            this.aliases.set(decoratedAlias(branchStatus.bot, alias), info);
        }
        setDefault(this.nodeLabels, group || 'nogroup', []).push(info);
    }
    // dstName 
    addEdge(srcBranchStatus, dst) {
        const src = aliasForBranch(srcBranchStatus);
        const srcInfo = this.aliases.get(src);
        const dstInfo = this.aliases.get(decoratedAlias(srcBranchStatus.bot, dst));
        ++srcInfo.importance;
        ++dstInfo.importance;
        if (this.isHidden(srcInfo.id) || this.isHidden(dstInfo.id)) {
            return;
        }
        const hasEdge = (edges, target) => edges.has(srcBranchStatus.def.name + '->' + target.id);
        const isForced = hasEdge(srcInfo.forcedEdges, dstInfo);
        if (!isForced && this.options.showOnlyForced) {
            return;
        }
        const isFiltered = hasEdge(srcInfo.filteredEdges, dstInfo);
        if (isFiltered && !this.options.showFiltered) {
            return;
        }
        const isGated = new Map(srcBranchStatus.def.edgeProperties).get(dst).lastGoodCLPath
        this.connectedNodes.add(srcInfo.id);
        this.connectedNodes.add(dstInfo.id);
        const edgeStyle = isForced ? (isGated ? 'gated' : 'forced') :
                hasEdge(srcInfo.blockAssetDests, dstInfo) ? 'blockAssets' : 'onRequest';
        this.usedEdgeStyles.add(edgeStyle);
        const styles = [...EDGE_STYLES[edgeStyle]];

        // prepare the tool tip of the edge to be as informative as possible
        let tooltipcontent = `${srcInfo.name} -> ${dstInfo.name} (${edgeStyle})\n`;
        tooltipcontent += `\n${srcInfo.name}:\n${srcInfo.tooltip}\n`;
        tooltipcontent += `\n${dstInfo.name}:\n${dstInfo.tooltip}\n`;
        if (isGated)
        {
            tooltipcontent += `\nlast good CL path:\n${isGated}`
        }

        const link = { src: srcInfo.id, dst: dstInfo.id, styles, tooltip: tooltipcontent, isForced };
        this.links.push(link);
    }
    // Nodes of different bots in the same stream share one node, whatever their streamSubpath.
    // A bot with two nodes in one stream keeps them apart, keyed by rootPath.
    findSharedNodes() {
        const byStream = new Map();
        for (const branchStatus of this.branchList) {
            const def = branchStatus.def;
            const key = def.uniqueBranch ? def.name : (def.stream || def.rootPath);
            setDefault(byStream, key, []).push(branchStatus);
        }
        const keyOf = new Map();
        for (const [key, members] of byStream) {
            const bots = new Set(members.map(b => b.bot));
            for (const b of members) {
                keyOf.set(b, bots.size === members.length ? key : b.def.rootPath);
            }
        }

        const streamMap = new Map();
        for (const branchStatus of this.branchList) {
            const key = keyOf.get(branchStatus);

            const [color, streams] = setDefault(streamMap, key, [null, []]);
            streams.push(branchStatus);
            const nodeColor = branchStatus.def.config.graphNodeColor;
            if (!color && nodeColor) {
                streamMap.set(key, [nodeColor, streams]);
            }
        }

        // create a shared info for each set of nodes monitoring the same stream
        for (const [k, v] of streamMap) {
            const [color, streams] = v;
            if (streams.length > 1) {

                // create a tooltip with information from all the branches
                let globalToolTip = '';
                for (const branchStatus of streams) {
                    let tooltip = `${branchStatus.bot} - ${branchStatus.def.rootPath}`;
                    if (branchStatus.def.aliases && branchStatus.def.aliases.length !== 0) {
                        const displayAliases = branchStatus.def.aliases.map(a => a === branchStatus.def.upperName ? branchStatus.display_name : a);
                        tooltip += ` (${displayAliases.join(', ')})`;
                    }
                    globalToolTip += tooltip + "\n";
                }
                globalToolTip = globalToolTip.trim();

                const info = new Info(k.replace(/[^\w]+/g, '_'), globalToolTip, k, streams);
                this.allInfos.push(info);
                if (color) {
                    info.graphNodeColor = color;
                }
                for (const branchStatus of streams) {
                    for (const alias of branchStatus.def.aliases) {
                        this.aliases.set(decoratedAlias(branchStatus.bot, alias), info);
                    }
                }
                setDefault(this.nodeLabels, 'nogroup', []).push(info);
            }
        }
    }
    getIdForBot(bot) {
        return (alias) => {
            const info = this.aliases.get(decoratedAlias(bot, alias));
            return info ? info.id : alias;
        };
    }
}