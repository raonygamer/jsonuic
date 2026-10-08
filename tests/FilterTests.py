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
FILTER = ROOT / 'regolith/index.cjs'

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
        self.manifest = self.work / 'data/bedrock_ui/shared/instanceddata.json'

    def run_filter(self):
        return subprocess.run(['node', str(FILTER), json.dumps({'compiler': COMPILER})],
            cwd=self.work, env={**os.environ, 'ROOT_DIR': str(self.project)}, capture_output=True, text=True)

    def test_compile_stage_register_and_preserve_sources(self):
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(self.source.exists())
        self.assertTrue(self.output.exists())
        self.assertTrue(self.manifest.exists())
        self.assertTrue((self.project / 'packs/RP/ui/reservoir.jsonui').exists())
        self.assertFalse((self.project / 'shared/instanceddata.json').exists())
        self.assertIn('1.0', self.output.read_text())
        self.assertEqual(json.loads((self.work / 'RP/ui/_ui_defs.json').read_text())['ui_defs'], ['ui/reservoir.json'])
        self.assertTrue(json.loads(self.manifest.read_text())['instances'])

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
        shutil.copyfile(self.source, self.source.with_name('second.jsonui'))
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
        (self.work / 'RP/ui/types.jsonui').write_text('!export structure Empty { click: ItemSlot; }')
        (self.work / 'RP/ui/_ui_defs.json').write_text('{// comment\n"ui_defs":["ui/reservoir.jsonui","ui/types.jsonui",]}')
        result = self.run_filter()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse((self.work / 'RP/ui/types.json').exists())
        self.assertEqual(json.loads((self.work / 'RP/ui/_ui_defs.json').read_text())['ui_defs'], ['ui/reservoir.json'])

    @unittest.skipUnless(shutil.which('rgl'), 'rgl not installed')
    def test_actual_rgl_local_export(self):
        # No game deployment: exercise the runner's settings, cwd and ROOT_DIR contract.
        cfg = {'name': 'compiler-filter-test', 'author': 'test',
            'packs': {'resourcePack': 'packs/RP', 'behaviorPack': 'packs/BP'},
            'regolith': {'formatVersion': '1.4.0', 'dataPath': 'packs/data',
                'filterDefinitions': {'bedrock_ui': {'runWith': 'nodejs', 'script': str(FILTER)}},
                'profiles': {'test': {'filters': [{'filter': 'bedrock_ui', 'settings': {'compiler': COMPILER}}],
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

unittest.main()
