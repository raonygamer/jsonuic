"""Exercise the filter with the actual compiler and isolated pack workspaces."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

COMPILER = str(Path(sys.argv.pop(1)).resolve())
ROOT = Path(__file__).resolve().parents[1]
FILTER = ROOT / 'jsonuic/index.cjs'

class FilterTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.project = Path(self.temp.name) / 'project'
        self.work = self.project / '.regolith/tmp'
        shutil.copytree(ROOT / 'examples/addon', self.project / 'packs')
        shutil.move(self.project / 'packs/shared', self.project / 'shared')
        shutil.copytree(self.project / 'packs/RP', self.work / 'RP')
        self.source = self.work / 'RP/ui/reservoir.jsonui'
        self.output = self.source.with_suffix('.json')
        self.manifest = self.work / 'data/jsonuic/shared/instanceddata.json'

    def run_filter(self, **settings):
        return subprocess.run(['node', str(FILTER), json.dumps({'compiler': COMPILER, **settings})],
            cwd=self.work, env={**os.environ, 'ROOT_DIR': str(self.project), **getattr(self, 'extra_env', {})}, capture_output=True, text=True)

    def test_compile_stage_register_and_preserve_sources(self):
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn('Parse and allocate', result.stdout)
        self.assertNotIn('Optimize control trees: anti-unification', result.stdout)
        self.assertEqual(result.stdout.count('[jsonuic] compile reservoir.jsonui'), 1)
        self.assertRegex(result.stdout, r'compile reservoir\.jsonui \([0-9.]+ ms\)')
        self.assertRegex(result.stdout, r'link reservoir\.jsonui \([0-9.]+ ms\)')
        self.assertRegex(result.stdout, r'done: 1 UI \([0-9.]+ ms\)')
        self.assertNotIn('declared bindings', result.stdout)
        self.assertNotIn('shared trees', result.stdout)
        self.assertFalse(self.source.exists())
        self.assertTrue(self.output.exists())
        self.assertTrue(self.manifest.exists())
        self.assertTrue((self.project / 'packs/RP/ui/reservoir.jsonui').exists())
        self.assertFalse((self.project / 'shared/instanceddata.json').exists())
        self.assertIn('1.0', self.output.read_text())
        self.assertEqual(json.loads((self.work / 'RP/ui/_ui_defs.json').read_text())['ui_defs'], ['ui/reservoir.json'])
        self.assertTrue(json.loads(self.manifest.read_text())['instances'])

    def test_verbose_logging_preserves_output(self):
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        document = self.output.read_bytes()
        self.output.unlink()
        self.source.write_text((self.project / 'packs/RP/ui/reservoir.jsonui').read_text())
        result = self.run_filter(verbose=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(document, self.output.read_bytes())
        self.assertIn('cached reservoir.jsonui', result.stdout)
        self.assertNotIn('RP/ui/reservoir.jsonui: Parse and allocate', result.stdout)

    def test_source_verbose_directive(self):
        original = self.source.read_text()
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        document = self.output.read_bytes()
        self.output.unlink()
        self.source.write_text(original.replace(';', '; !compiler verbose enable;', 1))
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('shared trees', result.stdout)
        self.assertEqual(document, self.output.read_bytes())
        self.output.unlink()
        self.source.write_text(original.replace(';', '; !compiler verbose enable; !compiler verbose disable;', 1))
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn('Parse and allocate', result.stdout)
        self.assertEqual(document, self.output.read_bytes())

    def track_compiles(self):
        self.calls = self.project / 'compiler-calls.jsonl'
        spy = self.project / 'spawn-spy.cjs'
        spy.write_text("const fs=require('node:fs'), cp=require('node:child_process'); "
                       "const original=cp.spawnSync; cp.spawnSync=function(file,args,options){ "
                       "fs.appendFileSync(" + json.dumps(str(self.calls)) + ",JSON.stringify(args)+'\\n'); "
                       "return original.call(this,file,args,options); }; ")
        self.extra_env = {'NODE_OPTIONS': '--require ' + json.dumps(str(spy))}

    def fresh_workspace(self):
        shutil.rmtree(self.work)
        shutil.copytree(self.project / 'packs/RP', self.work / 'RP')

    def call_count(self):
        return len(self.calls.read_text().splitlines()) if self.calls.exists() else 0

    def test_cache_reuses_plans_in_fresh_workspace(self):
        self.track_compiles()
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        calls = self.call_count()
        self.assertGreater(calls, 0)
        outputs = {str(p.relative_to(self.work)): p.read_bytes() for p in self.work.rglob('*') if p.is_file()}
        self.fresh_workspace()
        os.utime(self.source, None)  # Content, not timestamp, decides freshness.
        result = self.run_filter(verbose=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.call_count(), calls, result.stdout + result.stderr)
        self.assertIn('[jsonuic] cached', result.stdout)
        self.assertEqual(outputs, {str(p.relative_to(self.work)): p.read_bytes() for p in self.work.rglob('*') if p.is_file()})
        self.assertTrue(self.manifest.with_suffix('.json.d.ts').exists())
        self.assertFalse(list(self.work.glob('.bedrock-ui-filter-*')))

    def test_cache_invalidates_source_import_and_options(self):
        self.track_compiles()
        self.assertEqual(self.run_filter().returncode, 0)
        for change in ['source', 'import', 'compact']:
            before = self.call_count()
            self.fresh_workspace()
            if change == 'source':
                changed = self.source.read_text() + '\n// edited source\n'
                self.source.write_text(changed)
                (self.project / 'packs/RP/ui/reservoir.jsonui').write_text(changed)
            if change == 'import':
                imported = next((self.project / 'shared').glob('*.jsonui'))
                imported.write_text(imported.read_text() + '\n// edited dependency\n')
            result = self.run_filter(compact=change != 'compact')
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertGreater(self.call_count(), before)

    def test_cache_skips_unrelated_changes_and_rejects_deleted_import(self):
        self.track_compiles()
        self.assertEqual(self.run_filter().returncode, 0)
        before = self.call_count()
        self.fresh_workspace()
        (self.project / 'shared/unrelated.jsonui').write_text('!language latest;')
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.call_count(), before)
        self.fresh_workspace()
        imported = next(p for p in (self.project / 'shared').glob('*.jsonui') if p.name != 'unrelated.jsonui')
        imported.unlink()
        result = self.run_filter()
        self.assertNotEqual(result.returncode, 0)
        self.assertGreater(self.call_count(), before)
        self.assertFalse(self.output.exists())
        self.assertTrue(self.source.exists())

    def test_cache_recompiles_only_changed_document(self):
        self.track_compiles()
        second = self.project / 'packs/RP/ui/second.jsonui'
        second.write_text('!language latest; {"namespace":"second","main":{"type":"panel"}}')
        self.fresh_workspace()
        self.assertEqual(self.run_filter().returncode, 0)
        before = self.call_count()
        self.fresh_workspace()
        self.source.write_text(self.source.read_text() + '\n// changed\n')
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.call_count(), before + 2)  # One compile, then batch link.
        self.assertIn('cached second.jsonui', result.stdout)

    def test_cache_fingerprints_compiler_contents(self):
        self.track_compiles()
        compiler = self.project / ('compiler' + Path(COMPILER).suffix)
        shutil.copy2(COMPILER, compiler)
        result = self.run_filter(compiler=str(compiler))
        self.assertEqual(result.returncode, 0, result.stderr)
        before = self.call_count()
        self.fresh_workspace()
        # ELF and PE permit overlay bytes: same version/path, changed binary hash.
        with compiler.open('ab') as stream: stream.write(b'cache fingerprint test')
        result = self.run_filter(compiler=str(compiler))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertGreater(self.call_count(), before)

    def test_cache_corruption_and_output_collision(self):
        self.track_compiles()
        self.assertEqual(self.run_filter().returncode, 0)
        before = self.call_count()
        self.fresh_workspace()
        self.output.write_text('{"keep":true}')
        result = self.run_filter()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('collision', result.stderr)
        self.assertEqual(self.call_count(), before)
        self.assertEqual(self.output.read_text(), '{"keep":true}')
        self.fresh_workspace()
        for entry in (self.project / '.regolith/cache/jsonuic').glob('*.json'):
            entry.write_text('{ corrupt')
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertGreater(self.call_count(), before)

    def test_cache_scope_config_creation_and_changes(self):
        self.track_compiles()
        catalog = self.project / 'catalog'
        catalog.mkdir()
        (catalog / 'types.jsonui').write_text('!language 7; !export const VALUE = 1;')
        config = self.project / 'jsonui.config.json'
        config.write_text(json.dumps({'imports': {'@types': str(catalog)}}))
        authored = self.project / 'packs/RP/ui/reservoir.jsonui'
        authored.write_text('!language 7; !import { VALUE } from "@types/types.jsonui"; {"namespace":"test","main":{"type":"label","text":VALUE}}')
        self.fresh_workspace()
        self.assertEqual(self.run_filter().returncode, 0)
        before = self.call_count()
        self.fresh_workspace()
        # Newly created nearer config must invalidate even though old deps match.
        nearer = self.work / 'RP/jsonui.config.json'
        nearer.write_text(json.dumps({'imports': {'@types': str(catalog)}}))
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertGreater(self.call_count(), before)
        before = self.call_count()
        self.fresh_workspace()
        config.write_text(json.dumps({'imports': {'@types': 'missing'}}))
        result = self.run_filter()
        self.assertNotEqual(result.returncode, 0)
        self.assertGreater(self.call_count(), before)

    def test_native_interfaces_are_content_cached_and_revalidated(self):
        self.track_compiles()
        samples = self.project / 'bedrock-samples/ui'
        samples.mkdir(parents=True)
        vanilla = samples / 'common.json'
        vanilla.write_text('{"namespace":"common","base":{"type":"panel"}}')
        authored = self.project / 'packs/RP/ui/reservoir.jsonui'
        authored.write_text('!language latest; {"namespace":"example","root@common.base":{}}')
        self.fresh_workspace()
        settings = {'bedrockUi': str(samples)}
        result = self.run_filter(**settings)
        self.assertEqual(result.returncode, 0, result.stderr)
        bedrock = self.project / '.regolith/cache/jsonuic/bedrock.jxi'
        self.assertTrue(bedrock.exists())
        before = self.call_count()
        stamp = bedrock.stat().st_mtime_ns
        self.fresh_workspace()
        os.utime(vanilla, None)
        self.assertEqual(self.run_filter(**settings).returncode, 0)
        self.assertEqual(self.call_count(), before)
        self.assertEqual(bedrock.stat().st_mtime_ns, stamp)
        # Same-length replacement with the old timestamp must still invalidate.
        old = vanilla.stat()
        vanilla.write_text('{"namespace":"common","gone":{"type":"panel"}}')
        os.utime(vanilla, ns=(old.st_atime_ns, old.st_mtime_ns))
        self.fresh_workspace()
        result = self.run_filter(**settings)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Unresolved external control', result.stderr)
        self.assertTrue(self.source.exists())
        self.assertFalse(self.output.exists())
        added = samples / 'added.json'
        added.write_text('{"namespace":"common","base":{}}')
        self.fresh_workspace()
        self.assertEqual(self.run_filter(**settings).returncode, 0)
        added.unlink()
        self.fresh_workspace()
        self.assertNotEqual(self.run_filter(**settings).returncode, 0)

    def test_object_literal_edits_and_removed_project_exports(self):
        self.track_compiles()
        authored = self.project / 'packs/RP/ui/reservoir.jsonui'
        authored.write_text('!language latest; {"namespace":"test","main@second.base":{"text":"Hello"}}')
        second = authored.with_name('second.jsonui')
        second.write_text('!language latest; {"namespace":"second","base":{"type":"label"}}')
        self.fresh_workspace()
        self.assertEqual(self.run_filter().returncode, 0)
        self.fresh_workspace()
        self.source.write_text(self.source.read_text().replace('Hello', 'Goodbye'))
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('incremental)', result.stdout)
        self.assertEqual(json.loads(self.output.read_text())['main@second.base']['text'], 'Goodbye')
        second.unlink()
        self.fresh_workspace()
        result = self.run_filter()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Unresolved external control', result.stderr)
        self.assertFalse(self.output.exists())

    def test_corrupt_objects_are_rebuilt_and_project_catalog_is_checked(self):
        authored = self.project / 'packs/RP/ui/reservoir.jsonui'
        authored.write_text('!language latest; {"namespace":"test","main@native.base":{}}')
        native = authored.with_name('native.json')
        native.write_text('{"namespace":"native","base":{"type":"panel"}}')
        self.fresh_workspace()
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        for obj in (self.project / '.regolith/cache/jsonuic').glob('*.jxo'):
            obj.write_bytes(b'corrupt')
        self.fresh_workspace()
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        native.unlink()
        self.fresh_workspace()
        result = self.run_filter()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Unresolved external control', result.stderr)
        self.assertFalse(self.output.exists())

    def test_invalid_verbose_setting_is_rejected(self):
        self.assertNotEqual(self.run_filter(verbose='true').returncode, 0)
        self.assertFalse(self.output.exists())

    def test_shared_module_retains_ancestor_workspace_import_scopes(self):
        catalog = self.project / 'catalog'
        catalog.mkdir()
        (catalog / 'liquids.jsonui').write_text('!language 7; !export enum Liquid : Radix<3> { None; Lava; Water; }')
        (self.project / 'jsonui.config.json').write_text(json.dumps({'imports': {'@ages/core': 'catalog'}}))
        original = '!language 7; !import { Liquid } from "@ages/core/liquids.jsonui"; !export structure Data { Type: Liquid; }'
        (self.project / 'shared/protocol.jsonui').write_text(original)
        self.source.write_text('!language 7; !import { Data } from "@shared/protocol.jsonui"; '
                               '{"namespace":"scoped", "main":{"controls":[!use Data as data;]}} '
                               '!emitlayout(data) to "@shared/layout.json";')
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        emitted = json.loads((self.work / 'data/jsonuic/shared/layout.json').read_text())
        self.assertEqual(emitted['structures']['Data']['fields']['Type']['enum']['members']['Water'], 2)
        self.assertEqual((self.project / 'shared/protocol.jsonui').read_text(), original)
        self.assertFalse(list(self.work.glob('.bedrock-ui-filter-*')))

    def test_compact_default_preserves_strings_and_float_literals(self):
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        compact = self.output.read_text()
        self.assertEqual(len(compact.splitlines()), 1)
        self.assertIn('1.0', compact)
        document = json.loads(compact)
        self.output.unlink()
        self.source.write_text((self.project / 'packs/RP/ui/reservoir.jsonui').read_text())
        result = self.run_filter(compact=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        pretty = self.output.read_text()
        self.assertGreater(len(pretty.splitlines()), 1)
        self.assertEqual(json.loads(pretty), document)
        self.assertLess(len(compact), len(pretty))

    def test_invalid_compact_setting_is_rejected(self):
        self.assertNotEqual(self.run_filter(compact='false').returncode, 0)
        self.assertFalse(self.output.exists())

    def test_compile_error_writes_nothing(self):
        (self.work / 'RP/ui/broken.jsonui').write_text('{ invalid')
        result = self.run_filter()
        self.assertNotEqual(result.returncode, 0)
        self.assertTrue(self.source.exists())
        self.assertFalse(self.output.exists())
        self.assertFalse(self.manifest.exists())

    def test_existing_json_collision(self):
        self.output.write_text('{"keep":true}')
        result = self.run_filter()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('collision', result.stderr)
        self.assertEqual(self.output.read_text(), '{"keep":true}')
        self.assertTrue(self.source.exists())

    def test_duplicate_artifacts_across_documents(self):
        self.source.with_name('second.jsonui').write_text(self.source.read_text().replace('reservoir_example', 'second_example'))
        result = self.run_filter()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('collision', result.stderr)
        self.assertFalse(self.output.exists())

    def test_artifact_cannot_escape_workspace(self):
        self.source.write_text(self.source.read_text().replace('@shared/instanceddata.json', '../../../../escape.json'))
        result = self.run_filter()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('escapes', result.stderr)
        self.assertFalse(self.output.exists())

    def test_registration_comments_and_modules(self):
        (self.work / 'RP/ui/types.jsonui').write_text('!language 5; !export structure Empty { click: ItemSlot; }')
        (self.work / 'RP/ui/_ui_defs.json').write_text('{// comment\n"ui_defs":["ui/reservoir.jsonui","ui/types.jsonui",]}')
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('compile types.jsonui', result.stdout)
        self.assertFalse((self.work / 'RP/ui/types.json').exists())
        self.assertEqual(json.loads((self.work / 'RP/ui/_ui_defs.json').read_text())['ui_defs'], ['ui/reservoir.json'])

    @unittest.skipUnless(shutil.which('rgl'), 'rgl not installed')
    def test_actual_rgl_local_export(self):
        # No game deployment: exercise the runner's settings, cwd and ROOT_DIR contract.
        cfg = {'name': 'compiler-filter-test', 'author': 'test',
            'packs': {'resourcePack': 'packs/RP', 'behaviorPack': 'packs/BP'},
            'regolith': {'formatVersion': '1.4.0', 'dataPath': 'packs/data',
                'filterDefinitions': {'jsonuic': {'runWith': 'nodejs', 'script': str(FILTER)}},
                'profiles': {'test': {'filters': [{'filter': 'jsonuic', 'settings': {'compiler': COMPILER}}],
                    'export': {'target': 'local'}}}}}
        for folder in ['BP', 'data']:
            (self.project / 'packs' / folder).mkdir()
        (self.project / 'config.json').write_text(json.dumps(cfg))
        result = subprocess.run(['rgl', 'run', 'test', '--compat'], cwd=self.project, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        exported = list(self.project.glob('build/**/reservoir.json'))
        self.assertTrue(exported, result.stdout)
        self.assertFalse(list(self.project.glob('build/**/*.jsonui')))
        self.assertFalse((self.project / 'shared/instanceddata.json').exists())
        again = subprocess.run(['rgl', 'run', 'test', '--compat'], cwd=self.project, capture_output=True, text=True)
        self.assertEqual(again.returncode, 0, again.stdout + again.stderr)
        self.assertIn('[jsonuic] cached', again.stdout)

unittest.main(verbosity=2)
