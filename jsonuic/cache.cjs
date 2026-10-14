// Cache successful compiler plans, never build-workspace files. Every hit still
// passes through the host's collision, source protection and output validation.
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const hash = value => crypto.createHash('sha256').update(value).digest('hex');
const inside = (root, file) => {
    const rel = path.relative(root, file);
    return rel !== '..' && !rel.startsWith(`..${path.sep}`) && !path.isAbsolute(rel);
};
module.exports = function planCache({ project, workspace, scratch, shared, sharedSource, compiler, compact, verbose }) {
    const directory = path.join(project, '.regolith', 'cache', 'jsonuic');
    // Native realpath expands Windows 8.3 aliases; the JS realpath implementation
    // can retain RUNNER~1 while the C++ compiler reports the long user directory.
    const roots = Object.fromEntries(Object.entries({ shared, scratch, workspace })
        .map(([key, root]) => [key, fs.realpathSync.native(root)]));
    const trace = message => { if (verbose) console.info(`[jsonuic] Cache: ${message}`); };
    const encode = file => {
        file = path.resolve(file);
        try { file = fs.realpathSync.native(file); } catch {}
        for (const [root, directory] of Object.entries(roots))
            if (inside(directory, file)) return { root, path: path.relative(directory, file) };
        return { root: 'absolute', path: file };
    };
    const decode = file => {
        if (!file || typeof file.path !== 'string') throw new Error('Invalid cache path');
        if (file.root === 'absolute' && path.isAbsolute(file.path)) return file.path;
        const root = roots[file.root];
        if (!root) throw new Error('Invalid cache root');
        const resolved = path.resolve(root, file.path);
        if (!inside(root, resolved)) throw new Error('Cache path escapes root');
        return resolved;
    };
    const digest = file => {
        try { return hash(fs.readFileSync(file)); }
        catch (error) { if (error.code === 'ENOENT') return null; throw error; }
    };
    // Content hashes cover rebuilt/replaced executables even if their version and
    // timestamp did not change. Cache logic and host changes invalidate old plans.
    const identity = hash(JSON.stringify({ schema: 1, compiler, binary: digest(compiler),
        host: digest(path.join(__dirname, 'index.cjs')), cache: digest(__filename), objects: digest(path.join(__dirname, 'objects.cjs')),
        workspace, sharedSource, compact }));
    const cachePath = file => path.join(directory, hash(identity + JSON.stringify(encode(file))) + '.json');
    const checks = dependencies => {
        const paths = new Set(dependencies.map(file => decode(encode(file))));
        // Watch missing configs too: adding a nearer scope config changes import
        // resolution even when the formerly selected config did not change.
        for (const file of [...paths]) {
            let parent = path.dirname(file);
            for (;;) {
                paths.add(path.join(parent, 'jsonui.config.json'));
                const next = path.dirname(parent);
                if (next === parent) break;
                parent = next;
            }
        }
        return [...paths].sort().map(file => ({ file: encode(file), hash: digest(file) }));
    };
    return {
        get(file) {
            try {
                const entry = JSON.parse(fs.readFileSync(cachePath(file), 'utf8'));
                if (entry.identity !== identity || !Array.isArray(entry.checks) || !entry.checks.length) return null;
                const changed = entry.checks.find(check => digest(decode(check.file)) !== check.hash);
                if (changed) { trace(`input changed: ${decode(changed.file)}`); return null; }
                const bundle = entry.bundle;
                if (typeof bundle.document !== 'string' || !Array.isArray(bundle.artifacts) || !Array.isArray(bundle.dependencies)) return null;
                JSON.parse(bundle.document);
                bundle.dependencies = bundle.dependencies.map(decode);
                for (const artifact of bundle.artifacts) {
                    if (typeof artifact.path !== 'string' || typeof artifact.content !== 'string') return null;
                    artifact.source = decode(artifact.source);
                }
                return bundle;
            } catch (error) { trace(`miss for ${file}: ${error.message}`); return null; }
        },
        put(file, bundle, started) {
            let temporary;
            try {
                const dependencies = [...new Set([file, ...bundle.dependencies])];
                // Virtual archive entries need archive-aware fingerprints. Until
                // then, compile them normally rather than caching incomplete input.
                if (dependencies.some(file => digest(file) === null || Math.floor(fs.statSync(file).mtimeMs) > started)) {
                    trace(`not saved: an input was missing or modified during compilation of ${file}`);
                    return;
                }
                const entry = { identity, checks: checks(dependencies), bundle: {
                    ...bundle,
                    dependencies: bundle.dependencies.map(encode),
                    artifacts: bundle.artifacts.map(artifact => ({ ...artifact, source: encode(artifact.source) }))
                } };
                fs.mkdirSync(directory, { recursive: true });
                temporary = cachePath(file) + '.' + process.pid + '.' + crypto.randomBytes(6).toString('hex') + '.tmp';
                fs.writeFileSync(temporary, JSON.stringify(entry));
                fs.renameSync(temporary, cachePath(file));
            } catch (error) { trace(`not saved for ${file}: ${error.message}`); }
            finally { if (temporary) { try { fs.unlinkSync(temporary); } catch {} } }
        }
    };
};
