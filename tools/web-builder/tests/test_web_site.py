"""Static sites, managed worker handoff, build matching and streaming VPK output."""
import hashlib
import io
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import stage_port
import web_site


class WebSite(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.web = self.root / 'web'
        self.web.mkdir()
        (self.web / 'builder.py').write_text('def setup(): pass')
        (self.web / 'style.css').write_text(':root { --accent: red; }')
        (self.web / 'config.json').write_text('{"packageName": "sample.vpk"}')
        (self.root / 'recovered').mkdir()
        self.manifest = self.root / 'recovered/game-pack.json'
        self.game = {'scripting': 'mono', 'managed_dir': 'Demo_Data/Managed', 'install': 'private',
                     'builds': [{'name': 'v1', 'files': {'Demo_Data/Managed/Game.dll': 'a' * 64}}]}
        self.write_pack()
        self.site = self.root / 'site'

    def write_pack(self):
        self.manifest.write_text(json.dumps({'format': 1, 'name': 'sample', 'game': self.game,
                                             'assemblies': [{'name': 'Game'}]}))

    def test_checker_is_minimal_and_never_overwrites(self):
        stage_port.stage(self.root, self.site)
        web = self.site / 'web'
        self.assertEqual({f.name for f in web.iterdir()},
                         {'index.html', 'config.json', 'style.css', 'app.js', 'verify.js', 'py_runtime.js'})
        config = json.loads((web / 'config.json').read_text())
        self.assertEqual(config['game']['builds'], self.game['builds'])
        self.assertNotIn('install', config['game'])
        self.assertNotIn('packageName', config)
        self.assertTrue((web / 'style.css').read_text(encoding='utf-8').rstrip().endswith('--accent: red; }'))
        with self.assertRaises(FileExistsError):
            stage_port.stage(self.root, self.site)

    def test_builder_requires_package_name(self):
        (self.web / 'config.json').unlink()
        with self.assertRaisesRegex(ValueError, 'packageName'):
            stage_port.stage(self.root, self.site, self.root / 'base')

    def test_il2cpp_checker(self):
        self.game = {'binary': 'GameAssembly.dll',
                     'metadata': 'X_Data/il2cpp_data/Metadata/global-metadata.dat',
                     'builds': [{'name': 'v1', 'binary': '0' * 64, 'metadata': '1' * 64}]}
        self.write_pack()
        stage_port.stage(self.root, self.site)
        self.assertEqual(json.loads((self.site / 'web/config.json').read_text())['game'], self.game)
        with self.assertRaisesRegex(ValueError, 'Rewind'):
            stage_port.stage(self.root, self.root / 'other', self.root / 'base')

    def test_staged_inventory(self):
        web = web_site.stage_assets(self.site, port=self.root, files=(), packages=(),
                                    port_py={'nested/builder.py': 'web/builder.py'},
                                    radical_py={'cg_jobs.py': 'tools/web-builder/cg_jobs.py'})
        py = web / 'py'
        files = json.loads((py / 'files.json').read_text())['files']
        self.assertEqual([f['path'] for f in files], ['nested/builder.py', 'cg_jobs.py', 'packages.zip'])
        for spec in files:
            data = (py / spec['path']).read_bytes()
            self.assertEqual((spec['size'], spec['sha256']), (len(data), hashlib.sha256(data).hexdigest()))
        self.assertFalse((web / 'dxt.js').exists())
        self.assertFalse((web / 'py_runtime.js').exists())

    def make_base(self):
        base = self.root / 'base'
        names = ['aot/' + n for n in (
            'sources.tar.gz', 'bcl-win-11.tar.gz', 'headers.tar.gz', 'sdk.tar.gz',
            'llvm.wasm.gz', 'vita-elf-create.wasm', 'port/_framework/dotnet.js',
        )] + ['vpk/sce_sys/param.sfo', 'vpk/radical-game.txt']
        doc = {'format': 3, 'aot_mode': 'browser', 'files': [],
               'aot_toolchain': {'llvm_uncompressed': {'size': 1, 'sha256': 'a' * 64}}}
        for name in names:
            path = base / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b'fixture')
            doc['files'].append({'path': name, 'size': 7, 'sha256': hashlib.sha256(b'fixture').hexdigest()})
        (base / 'base-manifest.json').write_text(json.dumps(doc))
        return base

    def test_bad_base_leaves_no_site(self):
        base = self.make_base()
        (base / 'aot/sdk.tar.gz').write_bytes(b'changed')
        with self.assertRaisesRegex(ValueError, 'sdk.tar.gz'):
            stage_port.stage(self.root, self.site, base)
        self.assertFalse(self.site.exists())

    @unittest.skipUnless(shutil.which('node'), 'Node.js is required')
    def test_browser(self):
        base = self.make_base()
        (base / 'GameAssembly.dll').write_bytes(b'private')
        with patch.object(web_site, 'python_bundle', return_value=(b'fixture', {})):
            stage_port.stage(self.root, self.site, base)
        web = self.site / 'web'
        self.assertFalse((web / 'base/GameAssembly.dll').exists())
        self.assertEqual(json.loads((web / 'config.json').read_text())['packageName'], 'sample.vpk')
        for js in ('app.js', 'data.js', 'translate.js'):
            subprocess.run(['node', '--check', web / js], check=True)
        result = subprocess.check_output(['node', HERE / 'web_site_test.mjs', web.as_uri() + '/'])
        with zipfile.ZipFile(io.BytesIO(result)) as z:
            self.assertEqual(z.read('eboot.bin'), b'program')
            self.assertEqual(z.read('Data/level0'), b'level')
            self.assertIsNone(z.testzip())
