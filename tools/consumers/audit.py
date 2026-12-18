"""Offline consumer audit for OSF Animation.

Manifest-driven generalization of the December 2026 all-consumers audit
(build/all-consumers-20261202-090857/audit.py). For every consumer recorded in
manifest.json it runs, without launching the game:

  1. Registry inspection: each offline group's scene/sound definitions through
     the standalone production registry (osf-scene-registry-test --inspect).
  2. Papyrus contract check: every OSF/OSFAdvanced/OSFVoice call and OSFTypes struct
     member in consumer bytecode against the current dist/Scripts contract.
  3. Asset coverage: locate every referenced clip (loose files and BA2
     archives) and decode it with the native importers.

Usage: python audit.py <output-dir>   (invoked by tools/test-consumers.ps1)

Missing payloads are recorded as findings, never crashes, so the report stays
honest about what was actually covered.
"""
from pathlib import Path
import json, subprocess, sys, struct, zipfile, zlib

here = Path(__file__).resolve().parent
repo = here.parents[1]
base = repo.parent
binary = repo / 'build/windows/x64/releasedbg'
game = Path('C:/Program Files (x86)/Steam/steamapps/common/Starfield')
sys.path.insert(0, str(here))
from pex import Pex

out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)
manifest = json.loads((here / 'manifest.json').read_text(encoding='utf8'))
missing = []  # [context, path] pairs for everything we could not cover


def write(name, obj):
    (out / name).write_text(json.dumps(obj, indent=2), encoding='utf8')


def norm(s):
    return s.replace('\\', '/').lower().removeprefix('data/')


def resolve(rel):
    p = Path(rel)
    return p if p.is_absolute() else base / rel


def collect(source, label):
    """Return [(relative-name, bytes)] scene/sound definitions for one source."""
    kind = source['kind']
    path = resolve(source['path'])
    if not path.exists():
        missing.append([label, str(path)])
        return []
    if kind == 'zip':
        with zipfile.ZipFile(path) as z:
            files = [(f.split('/OSF/', 1)[1], z.read(f)) for f in z.namelist()
                     if '/OSF/' in f and f.lower().endswith(('.osf.json', '.sounds.json'))]
    else:  # modDir / dir: definitions live under <path>/OSF
        root = path / 'OSF'
        if not root.is_dir():
            missing.append([label, str(root)])
            return []
        files = [(str(f.relative_to(root)), f.read_bytes()) for f in root.rglob('*')
                 if f.is_file() and f.name.lower().endswith(('.osf.json', '.sounds.json'))]
    if source.get('floorOnly'):
        # Furniture definitions need a live game data handler to resolve form
        # references; keep only the floor file offline (matches the Dec audit).
        files = [(f, b) for f, b in files
                 if not f.split('/')[-1].startswith('ge-') or f.endswith('ge-floor.osf.json')]
    return files


def stage(label, files):
    dest = out / 'inputs' / label / 'Data/OSF'
    for name, data in files:
        target = dest / name
        target.parent.mkdir(exist_ok=True, parents=True)
        target.write_bytes(data)
    return dest.parents[1]


# --- 1. Registry inspection per offline group ------------------------------
registry_exe = binary / 'osf-scene-registry-test.exe'
for exe in (registry_exe,):
    if not exe.exists():
        sys.exit(f'missing {exe}; build it first (tools/test-consumers.ps1 does)')
catalog = {}
clips = {}
for label, sources in manifest['offlineGroups'].items():
    if label == 'comment':
        continue
    allow_duplicates = False
    if isinstance(sources, dict):
        allow_duplicates = bool(sources.get('allowDuplicateIds'))
        sources = sources['sources']
    files = []
    seen = set()
    for source in sources:
        prefix = (source['path'].rstrip('/').rsplit('/', 1)[-1] + '/') if len(sources) > 1 else ''
        for name, data in collect(source, label):
            if prefix + name in seen:
                continue
            seen.add(prefix + name)
            files.append((prefix + name, data))
    if not files:
        catalog[label] = {'blocked': 'no definition files found'}
        continue
    root = stage(label, files)
    try:
        p = subprocess.run([registry_exe, '--inspect', root], capture_output=True, timeout=30)
    except subprocess.TimeoutExpired:
        catalog[label] = {'blocked': 'standalone registry timed out'}
        continue
    try:
        report = json.loads(p.stdout)
    except json.JSONDecodeError:
        catalog[label] = {'blocked': 'registry output unparseable', 'exit': p.returncode,
                          'stderr': p.stderr.decode(errors='replace')[:400]}
        continue
    write(label + '-registry.json', report)
    paths = {norm(c) for n in report['entries'].values() for c in n['clips']}
    clips[label] = paths
    duplicates = sum('duplicate' in m for m in report['problems'])
    catalog[label] = dict(
        files=len(report['files']), nodes=report['nodes'],
        errors=sum(f['errors'] for f in report['files']),
        warnings=sum(f['warnings'] for f in report['files']),
        problems=len(report['problems']), clips=len(paths), exit=p.returncode)
    if allow_duplicates:
        catalog[label]['expectedDuplicates'] = duplicates
    print(label, catalog[label], flush=True)
write('catalog.json', catalog)

# --- 2. Papyrus bytecode contract check ------------------------------------
contracts = {k: Pex(repo / 'dist/Scripts' / (k + '.pex')).read() for k in ('OSF', 'OSFAdvanced', 'OSFVoice', 'OSFTypes')}
functions = {k.lower(): {f['name']: len(f['parameters']) for f in v['functions']} for k, v in contracts.items()}
members = {(m['struct'], m['name']) for m in contracts['OSFTypes']['members']}
pex = {}
for label, rel in manifest['pexConsumers'].items():
    if label == 'comment':
        continue
    root = resolve(rel)
    result = {'files': 0, 'calls': [], 'members': [], 'errors': []}
    if not root.exists():
        missing.append(['pex:' + label, str(root)])
        pex[label] = result
        continue
    for path in root.rglob('*.pex'):
        parsed = Pex(path).read()
        result['files'] += 1
        for f in parsed['functions']:
            types = dict(parsed['variables'][i][:2] for i in range(len(parsed['variables'])))
            types.update(dict(f['parameters'] + f['locals']))
            for ins in f['instructions']:
                a = ins['args']
                op = ins['opcode']
                if op == 25 and a[0] in ('osf', 'osfadvanced', 'osfvoice'):
                    row = [path.name, f['name'], a[0], a[1], len(a[-1])]
                    result['calls'].append(row)
                    if functions[a[0]].get(a[1]) != len(a[-1]):
                        result['errors'].append(row)
                if op in (38, 39):
                    owner = a[1] if op == 38 else a[0]
                    member = a[2] if op == 38 else a[1]
                    typ = types.get(owner, '')
                    if typ.startswith('osftypes:'):
                        row = [path.name, f['name'], typ, member]
                        result['members'].append(row)
                        if (typ.split(':')[-1], member) not in members:
                            result['errors'].append(row)
    pex[label] = result
    print(label, 'PEX', result['files'], len(result['calls']), len(result['members']), len(result['errors']), flush=True)
write('pex.json', pex)

# --- 3. Asset coverage and native decode -----------------------------------
decode = {}
assets = {}
if clips:
    wanted = set.union(*clips.values())
    found = {}
    suffixes = {'.af', '.glb', '.gltf', '.rig'}
    rig = 'meshes/actors/human/characterassets/skeleton.rig'
    wanted.add(rig)
    mods = base / 'MO2/mods'
    roots = [game / 'Data', *(p for p in mods.iterdir() if p.is_dir())]
    # Consumer payloads outside MO2/mods (e.g. workspace dist folders) carry
    # loose clips too; scan every directory source the offline groups name.
    for sources in manifest['offlineGroups'].values():
        if isinstance(sources, dict):
            sources = sources['sources']
        if not isinstance(sources, list):
            continue
        for source in sources:
            p = resolve(source['path'])
            if source['kind'] != 'zip' and p.is_dir() and not p.is_relative_to(mods) and p not in roots:
                roots.append(p)
    for root in roots:
        for f in root.rglob('*'):
            if f.suffix.lower() in suffixes:
                name = norm(str(f.relative_to(root)))
                if name in wanted:
                    found.setdefault(name, f)
    archives = [p for root in roots for p in root.glob('*.ba2')]
    archive_errors = []
    for archive in archives:
        try:
            with archive.open('rb') as fp:
                magic, version, t, count, off = struct.unpack('<4sI4sIQ', fp.read(24))
                if t != b'GNRL':
                    continue
                fp.seek(off)
                table = fp.read()
                pos = 0
                for i in range(count):
                    n = struct.unpack_from('<H', table, pos)[0]
                    pos += 2
                    name = norm(table[pos:pos + n].decode('utf8', errors='replace'))
                    pos += n
                    if name not in wanted or name in found:
                        continue
                    fp.seek((32 if version >= 2 else 24) + 36 * i + 16)
                    offset, packed, unpacked = struct.unpack('<QII', fp.read(16))
                    fp.seek(offset)
                    data = fp.read(packed or unpacked)
                    if packed:
                        data = zlib.decompress(data)
                    assert len(data) == unpacked
                    target = out / 'archive-clips' / name
                    target.parent.mkdir(exist_ok=True, parents=True)
                    target.write_bytes(data)
                    found[name] = target
        except Exception as e:
            archive_errors.append([str(archive), str(e)])
    af_exe = binary / 'osf-af-import-test.exe'
    gltf_exe = binary / 'osf-import-test.exe'
    for name, path in found.items():
        if name == rig:
            continue
        command = [af_exe, path, found[rig]] if path.suffix.lower() == '.af' else [gltf_exe, path]
        if not Path(command[0]).exists():
            decode[name] = dict(exit=-1, path=str(path), output='importer binary missing: ' + str(command[0]))
            continue
        p = subprocess.run(command, capture_output=True)
        decode[name] = dict(exit=p.returncode, path=str(path),
                            output=(p.stdout + p.stderr).decode(errors='replace')[:350])
    write('clip-decode.json', decode)
    assets = {k: dict(referenced=len(v),
                      decoded=sum(x in decode and decode[x]['exit'] == 0 for x in v),
                      failed=[x for x in sorted(v) if x in decode and decode[x]['exit'] != 0],
                      missing=sorted(v - found.keys()))
              for k, v in clips.items()}
    write('assets.json', dict(packs=assets, archiveErrors=archive_errors))
    for k, v in assets.items():
        print(k, 'assets', v['decoded'], len(v['failed']), len(v['missing']), flush=True)

# --- Summary ----------------------------------------------------------------
problems = []
for label, c in catalog.items():
    expected = c.get('expectedDuplicates', 0)
    if c.get('blocked'):
        problems.append(f'registry {label}: {c["blocked"]}')
    elif c.get('errors', 0) > expected or c.get('problems', 0) > expected:
        problems.append(f'registry {label}: {c.get("errors", 0)} errors, {c.get("problems", 0)} problems'
                        + (f' ({expected} expected duplicates)' if expected else ''))
for label, r in pex.items():
    if r['errors']:
        problems.append(f'pex {label}: {len(r["errors"])} contract mismatches')
for label, a in assets.items():
    if a['failed']:
        problems.append(f'assets {label}: {len(a["failed"])} clips failed to decode')
for ctx, path in missing:
    problems.append(f'missing payload [{ctx}]: {path}')
write('summary.json', dict(problems=problems, missing=missing,
                           groups={k: v for k, v in catalog.items()},
                           pex={k: dict(files=v['files'], calls=len(v['calls']), errors=len(v['errors'])) for k, v in pex.items()},
                           assets=assets))
print('OFFLINE AUDIT', 'CLEAN' if not problems else f'{len(problems)} findings', flush=True)
for p in problems:
    print(' -', p, flush=True)
sys.exit(0)
