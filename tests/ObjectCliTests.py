"""Frozen pre-object compiler outputs, incremental edits, and strict batch linking."""
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile

compiler = pathlib.Path(sys.argv[1]).resolve()
fixtures = pathlib.Path(__file__).parent / 'interfaces'

def run(*args, okay=True):
    result = subprocess.run([str(compiler), *map(str, args)], capture_output=True, text=True, encoding='utf-8')
    assert (result.returncode == 0) == okay, (args, result.stdout, result.stderr)
    return result

def normalize(value, root, outputs):
    if isinstance(value, str):
        return value.replace(str(root), '<fixtures>').replace(root.as_posix(), '<fixtures>').replace(str(outputs), '<outputs>').replace(outputs.as_posix(), '<outputs>').replace('<fixtures>\\', '<fixtures>/').replace('<outputs>\\', '<outputs>/')
    if isinstance(value, list): return [normalize(x, root, outputs) for x in value]
    if isinstance(value, dict): return {k: normalize(v, root, outputs) for k, v in value.items()}
    return value

with tempfile.TemporaryDirectory() as directory:
    root = (pathlib.Path(directory) / 'fixtures').resolve()
    shutil.copytree(fixtures, root)
    outputs = (pathlib.Path(directory) / 'outputs').resolve()
    outputs.mkdir()
    native = outputs / 'common.json'
    native.write_text('{"namespace":"common","button":{"type":"button"}}')
    catalog = outputs / 'common.jxi'
    run('--interface', native, '-o', catalog)
    native_folder = outputs / 'native'
    native_folder.mkdir()
    (native_folder / 'one.json').write_text(native.read_text())
    (native_folder / 'two.json').write_text('{"namespace":"common","button":{"$variant":1}}')
    (native_folder / '_ui_defs.json').write_text('{"ui_defs":[]}')
    (native_folder / 'ignored.jsonui').write_text('invalid source must not be catalogued')
    run('--interface', native_folder, '-o', catalog)
    symbols = json.loads(catalog.read_text())['symbols']
    assert len(symbols) == 1 and symbols[0]['variables'] == ['$variant']

    def output(source, linked=False):
        args = ['--link', source, '--reference', catalog] if linked else [source]
        run(*args, '--shared', outputs / 'shared', '--metadata', outputs / 'metadata.json',
            '--layout', outputs / 'layout.json', '-o', outputs / 'output.json', '--compact')
        result = {key: normalize(json.loads((outputs / (key + '.json')).read_text(encoding='utf-8')), root, outputs)
                  for key in ['output', 'metadata', 'layout']}
        result['metadata']['compiler_version'] = '<compiler>'
        return result

    for source in sorted(root.glob('*.jsonui')):
        if source.name == 'shared.jsonui': continue
        expected = json.loads(source.with_suffix('.expected.json').read_text(encoding='utf-8'))
        actual = output(source)
        if actual != expected:
            import difflib
            diff = '\n'.join(difflib.unified_diff(json.dumps(expected, indent=2, ensure_ascii=False).splitlines(), json.dumps(actual, indent=2, ensure_ascii=False).splitlines()))
            raise AssertionError(('cold baseline', source, diff[:6000]))
        obj = source.with_suffix('.jxo')
        run('--compile', source, '--shared', outputs / 'shared')
        assert output(obj, True) == expected, ('linked baseline', source)
        repeated = run('-c', source, '--shared', outputs / 'shared')
        assert '0 pieces reused' not in repeated.stderr, repeated.stderr
        assert output(obj, True) == expected, ('reused baseline', source)
        original = source.read_text(encoding='utf-8')
        # Shift unchanged bodies and edit one independent definition. Checks all source spans too.
        source.write_text(original.replace('{"namespace"', '{\n\n"namespace"').replace('Independent text', 'Changed independent text'), encoding='utf-8')
        run('--compile', source, '--shared', outputs / 'shared')
        assert output(obj, True) == output(source), ('edited incremental', source)
        source.write_text(original, encoding='utf-8')
    print('36 frozen clean/link/reuse fixtures and 36 incremental edits passed')

    # Repeated literal updates preserve encoded cache sections; later structural
    # edits must reparse against the cache's original source snapshot.
    literal_source = root / 'literal.jsonui'
    literal_object = literal_source.with_suffix('.jxo')
    literal_base = '!language latest; {"namespace":"literal","label":{"type":"label","text":"hello","size":[24,18]}}'
    literal_source.write_text(literal_base, encoding='utf-8')
    run('--compile', literal_source)
    for text, width in [('longer text', 28), ('x', 20), ('hello', 24)]:
        literal_source.write_text(literal_base.replace('hello', text).replace('[24,18]', f'[{width},18]'), encoding='utf-8')
        result = run('--compile', literal_source)
        assert 'optimization reused' in result.stderr, result.stderr
        assert output(literal_object, True) == output(literal_source)
    literal_source.write_text(literal_base[:-1] + ',"extra":{"type":"panel"}}', encoding='utf-8')
    result = run('--compile', literal_source)
    assert 'optimization reused' not in result.stderr
    assert output(literal_object, True) == output(literal_source)

    # Multi-input compile and link, with mutual references and distinct namespaces.
    a, b = root / 'a.jsonui', root / 'b.jsonui'
    a.write_text('!language latest; {"namespace":"a","screen@b.base":{"type":"panel"}}')
    b.write_text('!language latest; {"namespace":"b","base":{"type":"panel"},"other@a.screen":{}}')
    objects, linked = outputs / 'objects', outputs / 'linked'
    run('--compile', a, b, '--out-dir', objects)
    ao, bo = objects / 'a.jxo', objects / 'b.jxo'
    failure = run('--link', ao, '--out-dir', linked, okay=False)
    assert "Unresolved external control 'b.base'" in failure.stderr
    run('--link', ao, bo, '--out-dir', linked)
    assert (linked / 'a.json').exists() and (linked / 'b.json').exists()
    plan = json.loads(run('--link', ao, bo, '--plan').stdout)
    assert len(plan) == 2 and json.loads(plan[1]['document'])['namespace'] == 'b'
    timestamps = [ao.stat().st_mtime_ns, bo.stat().st_mtime_ns]
    run('--compile', a, b, '--out-dir', objects)
    assert timestamps == [ao.stat().st_mtime_ns, bo.stat().st_mtime_ns]
    native_b = outputs / 'b.json'
    native_b.write_text('{"namespace":"b","base":{"type":"panel"}}')
    run('--interface', native_b, '-o', outputs / 'b.jxi')
    run('--interface', b, '-o', outputs / 'bad-project.jxi', okay=False)
    run('--link', ao, '--reference', outputs / 'b.jxi', '-o', linked / 'a.json')
    saved = (linked / 'a.json').read_bytes()
    run('--link', ao, ao, '--out-dir', linked, okay=False)
    assert (linked / 'a.json').read_bytes() == saved
    run('--compile', a, b, '-o', objects / 'single.jxo', okay=False)
    run('--link', ao, bo, '-o', linked / 'single.json', okay=False)
    run('--link', ao, bo, '--out-dir', objects / '..' / 'objects', '--reference', outputs / 'b.jxi')
    # Original source/configuration files are unnecessary when linking.
    a.unlink(); b.unlink()
    run('-l', ao, bo, '--out-dir', linked)
    # Missing/invalid catalogs fail without altering existing output.
    bad = outputs / 'bad.jxi'; bad.write_text('{"format":"invalid"}')
    run('--link', ao, '--reference', bad, '-o', linked / 'a.json', okay=False)
    assert (linked / 'a.json').read_bytes() == saved
    # Truncated objects are errors on link and expendable caches on compilation.
    corrupt = outputs / 'corrupt.jxo'; corrupt.write_bytes(ao.read_bytes()[:20])
    run('--link', corrupt, okay=False)
    damaged = bytearray(ao.read_bytes()); damaged[-1] ^= 1
    corrupt.write_bytes(damaged)
    run('--link', corrupt, okay=False)
    a.write_text('!language latest; {"namespace":"a","screen":{"type":"label","text":"valid"}}')
    run('--compile', a, '-o', corrupt)
    before = corrupt.read_bytes()
    a.write_text('!language latest; {"broken":')
    run('--compile', a, '-o', corrupt, okay=False)
    assert corrupt.read_bytes() == before
    # A later invalid input must not publish an earlier successful compile.
    b.write_text('!language latest; {"namespace":"b"}')
    pending = outputs / 'unpublished'
    run('--compile', b, a, '--out-dir', pending, okay=False)
    assert not pending.exists()
    # Source overwrite and duplicate output basenames are refused.
    run('--compile', b, '-o', b, okay=False)
    nested = root / 'nested'; nested.mkdir()
    duplicate = nested / 'b.jsonui'; duplicate.write_text(b.read_text())
    run('--compile', b, duplicate, '--out-dir', pending, okay=False)
    assert not pending.exists()
    # Imported semantic changes invalidate reused pieces.
    dep = root / 'shared.jsonui'
    src = root / 'dsl_01.jsonui'
    run('--compile', src, '--shared', outputs / 'shared')
    dep.write_text(dep.read_text().replace('PAD = 3', 'PAD = 9'))
    run('--compile', src, '--shared', outputs / 'shared')
    assert output(src.with_suffix('.jxo'), True) == output(src)
    # Re-resolve layout destinations when --shared changes, even with unchanged sources.
    redirected = outputs / 'redirected'
    run('--compile', src, '--shared', redirected)
    run('--link', src.with_suffix('.jxo'), '--out-dir', linked)
    assert (redirected / 'fixture.layout.json').exists()
print('Batch resolution, catalog errors, corruption, input protection and invalidation passed')
