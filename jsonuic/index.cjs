// Regolith/rgl host. The compiler library itself performs no filesystem writes.
const fs = require('node:fs');
const path = require('node:path');
const { spawnSync } = require('node:child_process');

function inside(root, file) {
    const rel = path.relative(root, file);
    return rel !== '..' && !rel.startsWith(`..${path.sep}`) && !path.isAbsolute(rel);
}
function files(root) {
    if (!fs.existsSync(root)) return [];
    return fs.readdirSync(root, { withFileTypes: true }).sort((a, b) => a.name.localeCompare(b.name))
        .flatMap(entry => {
            const file = path.join(root, entry.name);
            if (entry.isSymbolicLink()) throw new Error(`Symlinks are not supported in filter inputs: ${file}`);
            return entry.isDirectory() ? files(file) : [file];
        });
}
function write(file, content) {
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.writeFileSync(file, content);
}
async function run() {
    const settings = JSON.parse(process.argv[2] || '{}');
    for (const key of Object.keys(settings)) {
        if (!['compiler', 'shared', 'register', 'compact', 'verbose', 'bedrockUi'].includes(key)) throw new Error(`Unknown setting: ${key}`);
    }
    if (settings.compact !== undefined && typeof settings.compact !== 'boolean')
        throw new Error('compact must be a boolean');
    if (settings.verbose !== undefined && typeof settings.verbose !== 'boolean')
        throw new Error('verbose must be a boolean');
    if (settings.bedrockUi !== undefined && (typeof settings.bedrockUi !== 'string' || !settings.bedrockUi))
        throw new Error('bedrockUi must be a nonempty directory path');
    const verbose = settings.verbose === true;
    const compact = settings.compact !== false;
    if (settings.register !== undefined && typeof settings.register !== 'boolean')
        throw new Error('register must be a boolean');
    if (!process.env.ROOT_DIR) throw new Error('Run this filter through rgl/Regolith (ROOT_DIR is required).');
    const project = fs.realpathSync(process.env.ROOT_DIR);
    const workspace = fs.realpathSync(process.cwd());
    if (workspace === project) throw new Error('Filter must run in a temporary build workspace.');
    const compilerSetting = settings.compiler || process.env.JSONUIC;
    const localCompiler = path.resolve(__dirname, '../build', process.platform === 'win32' ? 'jsonuic.exe' : 'jsonuic');
    const compiler = compilerSetting
        ? path.resolve(project, compilerSetting)
        : fs.existsSync(localCompiler) ? localCompiler : await require('./download.cjs')();
    if (!fs.existsSync(compiler)) throw new Error(`Compiler not found: ${compiler}. Build jsonuic with cmake --build build, or set settings.compiler.`);
    const sharedSource = path.resolve(project, settings.shared || 'shared');
    const sharedOutput = path.join(workspace, 'data/jsonuic/shared');
    const inputs = files(path.join(workspace, 'RP')).filter(file => file.endsWith('.jsonui'));
    for (const input of inputs)
        if (fs.existsSync(input.replace(/\.jsonui$/, '.json')))
            throw new Error(`Output collision: ${input.replace(/\.jsonui$/, '.json')}`);
    // Keep staged shared modules below the build workspace so ancestor import
    // scopes remain reachable (not under the unrelated OS temporary directory).
    // Stable import IDs let objects survive Regolith workspace reconstruction.
    const scratch = path.join(workspace, '.bedrock-ui-filter-stage');
    fs.rmSync(scratch, { recursive: true, force: true });
    fs.mkdirSync(scratch);

    const shared = path.join(scratch, 'shared');
    try {
        // Resolve imports against a copy; !emitlayout never touches project/shared.
        files(sharedSource); // Reject links before copying.
        if (fs.existsSync(sharedSource)) fs.cpSync(sharedSource, shared, { recursive: true });
        else fs.mkdirSync(shared);
        const cache = require('./cache.cjs')({ project, workspace, scratch, shared, sharedSource, compiler, compact, verbose });
        let compiledFiles = 0, cachedFiles = 0;
        const report = (file, bundle) => {
            const name = path.relative(workspace, file).split(path.sep).join('/');
            const fileVerbose = verbose || bundle.verbose === true;
            for (const stage of fileVerbose ? bundle.stages ?? [] : [])
                console.info(`[jsonuic] ${name}: ${stage.name} (${stage.milliseconds.toFixed(2)} ms)`);
            if (bundle.statistics) {
                const s = bundle.statistics;
                const t = s.optimization?.control_trees;
                const log = message => console.info(`[jsonuic] ${name}: ${message}`);
                if (!fileVerbose) {
                    log(`${s.bindings} declared bindings, ${s.output_bytes} bytes, ${s.compile_ms.toFixed(2)} ms`);
                } else {
                    log(`${s.bindings} declared bindings (${s.binding_types.view ?? 0} view)`);
                    log(`${s.controls} control bodies, ${s.definitions} definitions, ${s.template_specializations} template specializations`);
                    log(`${s.output_bytes} bytes, ${s.compile_ms.toFixed(2)} ms`);
                    if (t) {
                        log(`${t.shared_bases} shared trees, ${t.factored_instances} factored instances, ${t.inlined_specializations} inlined specializations`);
                        log(`Trees: ${t.saved_bytes} bytes saved (compact)`);
                    }
                    const p = s.optimization?.payload_transport;
                    if (p) log(`Payloads: ${p.relayed_slots} slots, ${p.moved_decoders} moved decoders, ${p.removed_bindings} fewer bindings`);
                    const d = s.optimization?.decoders;
                    if (d) log(`Decoders: ${d.shared_expressions} shared expressions, ${d.saved_bytes} bytes saved`);
                    const r = s.optimization?.relays;
                    if (r) log(`Relays: ${r.removed_bindings} fewer bindings`);
                    const placement = s.optimization?.placement;
                    if (placement) log(`Placement: ${placement.moved_decoders} moved decoders, ${placement.fused_decoders} direct decodes`);
                    const n = s.optimization?.names;
                    if (n) log(`Names: ${n.renamed} compacted, ${n.saved_bytes} bytes saved`);
                    const e = s.optimization?.expressions;
                    if (e) log(`Expressions: ${e.simplified} simplified, ${e.saved_bytes} bytes saved`);
                }
            }
        };
        const compile = file => {
            const name = path.relative(workspace, file).split(path.sep).join('/');
            const cached = cache.get(file);
            if (cached) {
                ++cachedFiles;
                console.info(`[jsonuic] ${name}: unchanged (cached)`);
                return cached;
            }
            const started = Date.now();
            const result = spawnSync(compiler, [file, '--shared', shared, '--plan', ...(compact ? ['--compact'] : [])], {
                encoding: 'utf8', maxBuffer: 128 * 1024 * 1024
            });
            if (result.error) throw result.error;
            if (result.status !== 0) throw new Error(result.stderr.trim() || `Compilation failed: ${file}`);
            const bundle = JSON.parse(result.stdout);
            ++compiledFiles;
            cache.put(file, bundle, started);
            report(file, bundle);
            return bundle;
        };
        const objectBuild = require('./objects.cjs')({ project, workspace, compiler, shared, inputs, files, settings, cache, report });
        const bundles = objectBuild.bundles;
        compiledFiles += objectBuild.compiled;
        cachedFiles += objectBuild.cached;
        const dependencies = new Set(bundles.flatMap(bundle => bundle.dependencies).map(file => path.resolve(file)));
        const outputs = new Map();
        const registered = [];
        const modules = new Set();
        const add = (file, content) => {
            file = path.resolve(file);
            if (![shared, ...['RP', 'BP', 'data'].map(p => path.join(workspace, p))].some(root => inside(root, file)))
                throw new Error(`Output escapes the build workspace: ${file}`);
            if (inside(sharedOutput, file))
                throw new Error(`Use @shared/ for layouts in the reserved shared output directory: ${file}`);
            if (file === path.join(workspace, 'RP/ui/_ui_defs.json'))
                throw new Error('Layout output cannot replace _ui_defs.json');
            if (dependencies.has(file)) throw new Error(`Output would overwrite a source: ${file}`);
            if (outputs.has(file) || fs.existsSync(file)) throw new Error(`Output collision: ${file}`);
            outputs.set(file, content + '\n');
        };
        for (const bundle of bundles) {
            const document = JSON.parse(bundle.document);
            const relative = path.relative(path.join(workspace, 'RP'), bundle.file).split(path.sep).join('/');
            if (Object.keys(document).length) {
                if (typeof document.namespace !== 'string' || !document.namespace)
                    throw new Error(`${bundle.file}: UI documents require a namespace; keep declaration-only modules empty.`);
                const output = bundle.file.replace(/\.jsonui$/, '.json');
                add(output, bundle.document); // Do not reserialize: keep floating-point literals intact.
                registered.push(relative.replace(/\.jsonui$/, '.json'));
            } else modules.add(relative);
            for (const artifact of bundle.artifacts) {
                const target = artifact.path.startsWith('@shared/')
                    ? path.resolve(shared, artifact.path.slice(8))
                    : path.resolve(path.dirname(artifact.source), artifact.path);
                if (artifact.path.startsWith('@shared/') && !inside(shared, target))
                    throw new Error(`Layout path escapes @shared: ${artifact.path}`);
                add(target, artifact.content);
            }
        }
        // Companion literal declarations let TS check instance/member paths without
        // loading or parsing the manifest at runtime. Refresh copied declarations.
        for (const [file, content] of [...outputs]) {
            if (!inside(shared, file) || !file.endsWith('.json')) continue;
            const declaration = file + '.d.ts';
            if (dependencies.has(declaration) || outputs.has(declaration))
                throw new Error(`Declaration output collision: ${declaration}`);
            outputs.set(declaration, '// Generated from the emitted layout; do not edit.\n' +
                'declare const layout: ' + content.trim() + ';\nexport default layout;\n');
        }
        // Validate registration before committing any output or removing .jsonui files.
        const defsPath = path.join(workspace, 'RP/ui/_ui_defs.json');
        let definitions;
        if (settings.register !== false && (registered.length || modules.size)) {
            if (fs.existsSync(defsPath)) {
                // _ui_defs.json is native JSONC, not an authored compiler module.
                // Keep the compiler's comment/trailing-comma normalization while
                // supplying a header only on this temporary host-created wrapper.
                const defsSource = path.join(scratch, 'ui-definitions.jsonui');
                fs.writeFileSync(defsSource, '!language 1;\n' + fs.readFileSync(defsPath, 'utf8'));
                definitions = JSON.parse(compile(defsSource).document);
            } else definitions = { ui_defs: [] };
            if (!Array.isArray(definitions.ui_defs) || !definitions.ui_defs.every(p => typeof p === 'string'))
                throw new Error(`${defsPath}: ui_defs must be an array of paths`);
            definitions.ui_defs = [...new Set([
                ...definitions.ui_defs.filter(p => !modules.has(p)).map(p => p.replace(/\.jsonui$/, '.json')),
                ...registered
            ])];
        }
        for (const [file, content] of outputs) write(file, content);
        // Reserved build-data directory, available to the following script bundler.
        fs.rmSync(sharedOutput, { recursive: true, force: true });
        fs.mkdirSync(path.dirname(sharedOutput), { recursive: true });
        fs.cpSync(shared, sharedOutput, { recursive: true });
        if (definitions) write(defsPath, JSON.stringify(definitions, null, compact ? undefined : 4) + '\n');
        for (const file of inputs) fs.unlinkSync(file);
        console.log(`${registered.length} UI document(s); ${compiledFiles} file(s) compiled, ${cachedFiles} cached; shared files staged in data/jsonuic/shared.`);
    } finally {
        fs.rmSync(scratch, { recursive: true, force: true });
    }
}
run().catch(error => {
    console.error(`[jsonuic] ${error.message}`);
    process.exitCode = 1;
});
