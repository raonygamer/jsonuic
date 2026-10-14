// Persistent object/interface cache. Only the caller publishes linked pack files.
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const { spawnSync } = require('node:child_process');
const hash = value => crypto.createHash('sha256').update(value).digest('hex');
module.exports = function objects({ project, workspace, compiler, shared, inputs, files, settings, cache, report }) {
    const directory = path.join(project, '.regolith/cache/jsonuic');
    fs.mkdirSync(directory, { recursive: true });
    const compilerHash = hash(fs.readFileSync(compiler));
    const invoke = args => {
        const result = spawnSync(compiler, args, { encoding: 'utf8', maxBuffer: 128 * 1024 * 1024 });
        if (result.error) throw result.error;
        if (result.status !== 0) throw new Error(result.stderr.trim() || `jsonuic ${args[0]} failed`);
        return result;
    };
    const read = file => { try { return fs.readFileSync(file, 'utf8'); } catch { return ''; } };
    const save = (file, content) => {
        const temporary = file + `.${process.pid}.tmp`;
        fs.writeFileSync(temporary, content);
        fs.renameSync(temporary, file);
    };
    const catalog = (name, sources, args) => {
        const output = path.join(directory, name + '.jxi');
        const state = output + '.state.json';
        const fingerprint = hash(JSON.stringify([compilerHash, sources.map(file => [file, hash(fs.readFileSync(file))])]));
        let previous;
        try { previous = JSON.parse(read(state)); } catch {}
        if (previous?.fingerprint !== fingerprint || previous?.output !== hash(read(output))) {
            const start = performance.now();
            invoke(['--interface', ...args, '-o', output]);
            console.info(`[jsonuic] interface ${name}.jxi (${(performance.now() - start).toFixed(1)} ms)`);
            save(state, JSON.stringify({ fingerprint, output: hash(read(output)) }));

        }
        return output;
    };
    const references = [];
    const bedrock = settings.bedrockUi && path.resolve(project, settings.bedrockUi);
    if (bedrock) {
        if (!fs.existsSync(bedrock) || !fs.statSync(bedrock).isDirectory())
            throw new Error(`Bedrock UI directory not found: ${bedrock}`);
        references.push(catalog('bedrock', files(bedrock), [bedrock]));
    }
    const native = files(path.join(workspace, 'RP/ui')).filter(file => file.endsWith('.json') && path.basename(file) !== '_ui_defs.json');
    if (native.length) references.push(catalog('project', native, native));
    // File paths, not basenames: nested sources may have identical filenames.
    const objectPaths = inputs.map(file => path.join(directory, hash(compilerHash + file) + '.jxo'));
    const cached = inputs.map(file => cache.get(file));
    const statePath = path.join(directory, 'link-state.json');
    let previousState;
    try { previousState = JSON.parse(read(statePath)); } catch {}
    const started = Date.now();
    let compiled = 0;
    const timings = new Map();
    for (let i = 0; i < inputs.length; ++i) {
        if (cached[i] && fs.existsSync(objectPaths[i]) &&
            previousState?.objects?.[objectPaths[i]] === hash(fs.readFileSync(objectPaths[i]))) continue;
        const start = performance.now();
        const result = invoke(['--compile', inputs[i], '--shared', shared, '-o', objectPaths[i], ...(settings.verbose ? ['--verbose'] : [])]);
        timings.set(i, performance.now() - start);
        ++compiled;
        const incremental = result.stderr.includes('(incremental)') ? ', incremental' : '';
        console.info(`[jsonuic] compile ${path.basename(inputs[i])} (${timings.get(i).toFixed(1)} ms${incremental})`);
        if (settings.verbose) process.stdout.write(result.stderr);
    }
    const objectHashes = Object.fromEntries(objectPaths.map(file => [file, hash(fs.readFileSync(file))]));
    const fingerprint = hash(JSON.stringify([compilerHash, hash(fs.readFileSync(__filename)), settings.compact !== false,
        shared, objectHashes, references.map(file => [file, hash(read(file))]) ]));
    let plans;
    if (cached.every(Boolean) && previousState?.fingerprint === fingerprint) {
        plans = cached;
    } else if (inputs.length) {
        const start = performance.now();
        const result = invoke(['--link', ...objectPaths, ...references.flatMap(file => ['--reference', file]),
            '--shared', shared, '--plan', ...(settings.compact !== false ? ['--compact'] : [])]);
        console.info(`[jsonuic] link ${inputs.length === 1 ? path.basename(inputs[0]) : inputs.length + ' files'} (${(performance.now() - start).toFixed(1)} ms)`);
        const linked = JSON.parse(result.stdout);
        plans = inputs.length === 1 ? [linked] : linked;
        for (let i = 0; i < inputs.length; ++i) {
            plans[i].statistics.compile_ms = timings.get(i) ?? 0;
            plans[i].statistics.output_bytes = Buffer.byteLength(plans[i].document + '\n');
            cache.put(inputs[i], plans[i], started);
        }
        save(statePath, JSON.stringify({ fingerprint, objects: objectHashes }));
    } else plans = [];
    for (let i = 0; i < plans.length; ++i) {
        if (!timings.has(i)) console.info(`[jsonuic] cached ${path.basename(inputs[i])}`);
        else report(inputs[i], plans[i]);
    }
    return { bundles: plans.map((plan, i) => ({ file: inputs[i], ...plan })), compiled, cached: inputs.length - compiled };
};
