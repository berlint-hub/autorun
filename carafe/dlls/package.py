#!/usr/bin/env python3
"""Pack the Carafe builds of FEX and DXVK the way a card downloads them.

    package.py fex  <FEX build folder> <FEX checkout> <output folder>
    package.py fex-experimental <FEX build folder> <FEX checkout> <output folder>
    package.py dxvk <DXVK build folder> <DXVK checkout> <output folder>
    package.py sarek <Sarek build folder> <Sarek checkout> <output folder>

Each makes <name>-carafe-<version>.tar.gz, laid out like a DXVK release:
<name>-carafe-<version>/x32/*.dll for 32-bit programs and x64/*.dll for 64-bit
ones (FEX's x64 since 2612-3 and, for the experimental one, 2612-8). The version is the one in versions.txt, and the launcher
(horizon-wine/source/dxvk_releases.c) looks for a release tagged
<name>-carafe-<version> that holds an asset of that name. The experimental FEX
(build-fex.sh ... experimental) is fex-experimental-<version> throughout.
DXVK-Sarek (build-sarek.sh) is dxvk-sarek-<version> throughout, with ddraw.dll
for 32-bit programs only.
"""
import gzip
import hashlib
import io
import json
import re
import shutil
import struct
import subprocess
import sys
import tarfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FEX_REVISION = '89de358992ff7d14a789010f320d067866d9697d'
DXVK_REVISION = 'b1a1c99ab52b687cf950d62c88bc2fa316b41663'
DXVK_DLLS = ('d3d8.dll', 'd3d9.dll', 'd3d10core.dll', 'd3d11.dll', 'dxgi.dll')
SAREK_REPOSITORY = 'berlint-hub/dxvk-sarek'
SAREK_DLLS = {'x32': ('ddraw.dll',) + DXVK_DLLS, 'x64': DXVK_DLLS}
MACHINES = {'x32': (0x014c, 0x10b), 'x64': (0x8664, 0x20b), 'arm64': (0xaa64, 0x20b),
            'arm64ec': (0x8664, 0x20b)}
# FEX's modules: where build-fex.sh leaves each, its place in the archive, its
# kind and the DLLs the runtime gives it to import from.
FEX_DLLS = (('Bin/libwow64fex.dll', 'x32', 'arm64', {'ntdll.dll', 'wow64.dll'}),
            ('x64/Bin/libarm64ecfex.dll', 'x64', 'arm64ec', {'ntdll.dll'}))


def versions():
    found = {}
    for line in (HERE / 'versions.txt').read_text().splitlines():
        line = line.split('#', 1)[0].strip()
        if line:
            key, value = line.split('=', 1)
            found[key.strip()] = value.strip()
    for key in ('fex', 'fex-experimental', 'dxvk', 'sarek'):
        if not re.fullmatch(r'\d+(\.\d+)*-\d+', found.get(key, '')):
            sys.exit(f'versions.txt: {key} must look like 1.2.3-4')
    return found


def digest(data):
    return hashlib.sha256(data).hexdigest()


def check_image(path, kind):
    """The checks the launcher makes before it lets a DLL be used."""
    data = Path(path).read_bytes()
    machine, magic = MACHINES[kind]
    if len(data) < 64 or data[:2] != b'MZ':
        sys.exit(f'{path} is not a PE image')
    offset = struct.unpack_from('<I', data, 0x3c)[0]
    if (offset < 64 or offset > len(data) - 26 or data[offset:offset + 4] != b'PE\0\0' or
            struct.unpack_from('<H', data, offset + 4)[0] != machine or
            struct.unpack_from('<H', data, offset + 24)[0] != magic or
            not struct.unpack_from('<H', data, offset + 22)[0] & 0x2000):
        sys.exit(f'{path} is not a {kind} DLL')
    return data


def tool(name):
    path = shutil.which(name)
    if not path:
        sys.exit(f'Missing {name}; put llvm-mingw on PATH')
    return path


def patches(folder):
    return {p.name: digest(p.read_bytes()) for p in sorted((HERE / folder).glob('*.patch'))}


def write_archive(output, top, files):
    """files: archive path under top -> bytes. Plain ustar, sorted, no owner or
    time, so the same input makes the same archive."""
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode='w', format=tarfile.USTAR_FORMAT) as tar:
        for name in sorted(files):
            info = tarfile.TarInfo(f'{top}/{name}')
            if len(info.name) > 99:
                sys.exit(f'{info.name} is too long for the launcher to read')
            info.size = len(files[name])
            info.mode = 0o644
            tar.addfile(info, io.BytesIO(files[name]))
    output.mkdir(parents=True, exist_ok=True)
    path = output / f'{top}.tar.gz'
    with open(path, 'wb') as f, gzip.GzipFile(fileobj=f, mode='wb', mtime=0, filename='') as z:
        z.write(raw.getvalue())
    print(f'{path}: {path.stat().st_size} bytes, sha256 {digest(path.read_bytes())}')
    return path


# Horizon does not let a program read the virtual counter or touch the virtual
# timer (CNTKCTL_EL1 keeps EL0VCTEN and EL0VTEN off): such an instruction traps
# as an illegal one, as FEX-2611's RDRAND fallback did when its module was
# loaded (__builtin_readcyclecounter() reads CNTVCT_EL0). MRS and MSR of op0 3,
# op1 3, CRn 14: CNTVCT_EL0, CNTVCTSS_EL0 and the CNTV_* timer registers.
VIRTUAL_COUNTER_ACCESS = ((0xFFDFFFE0, 0xD51BE040, 'CNTVCT_EL0'), (0xFFDFFFE0, 0xD51BE0C0, 'CNTVCTSS_EL0'),
                          (0xFFDFFF00, 0xD51BE300, 'CNTV_*_EL0'))


def virtual_counter_accesses(data):
    """The instructions in a PE image's executable sections that Horizon traps."""
    offset = struct.unpack_from('<I', data, 0x3c)[0]
    sections = offset + 24 + struct.unpack_from('<H', data, offset + 20)[0]
    found = []
    for section in range(struct.unpack_from('<H', data, offset + 6)[0]):
        size, rva, raw_size, raw = struct.unpack_from('<IIII', data, sections + section * 40 + 8)
        if not struct.unpack_from('<I', data, sections + section * 40 + 36)[0] & 0x20000000:
            continue
        for at in range(raw, min(raw + min(size, raw_size), len(data)) - 3, 4):
            word = struct.unpack_from('<I', data, at)[0]
            found += [(rva + at - raw, register) for mask, value, register in VIRTUAL_COUNTER_ACCESS
                      if word & mask == value]
    return found


def has_arm64ec_metadata(data):
    """Whether the load config points to the metadata that makes an x64 image an ARM64EC one."""
    offset = struct.unpack_from('<I', data, 0x3c)[0]
    sections = offset + 24 + struct.unpack_from('<H', data, offset + 20)[0]
    config = struct.unpack_from('<I', data, offset + 24 + 192)[0]
    for section in range(struct.unpack_from('<H', data, offset + 6)[0]):
        size, rva, raw_size, raw = struct.unpack_from('<IIII', data, sections + section * 40 + 8)
        if rva <= config and config - rva + 208 <= raw_size:
            return struct.unpack_from('<Q', data, raw + config - rva + 200)[0] != 0
    return False


def fex_exports(kind):
    """What the runtime's side asks of FEX's module: wow64.dll, or ntdll of an ARM64EC process."""
    if kind == 'arm64ec':
        return set(re.findall(r'^@ (?:stdcall|extern) (\w+)',
                              (ROOT / 'dlls/winebox64ec/winebox64ec.spec').read_text(), re.M))
    return set(re.findall(r'GET_PTR\( (BTCpu\w+|__wine_get_unix_opcode) \)',
                          (ROOT / 'dlls/wow64/syscall.c').read_text()))


def fex_module(dll, kind, imports, output):
    """The module without its debug information, once it is one the runtime can load."""
    name = dll.name
    stripped = output / name
    subprocess.run([tool('llvm-strip'), '--strip-debug', '-o', str(stripped), str(dll)], check=True)
    data = check_image(stripped, kind)
    if kind == 'arm64ec' and not has_arm64ec_metadata(data):
        sys.exit(f'{name} lacks ARM64EC metadata')
    trapped = virtual_counter_accesses(data)
    if trapped:
        sys.exit(f'{name} reads registers Horizon does not let a program read: ' +
                 ', '.join(f'{register} at RVA {rva:#x}' for rva, register in trapped[:4]))
    info = subprocess.check_output([tool('llvm-readobj'), '--coff-imports', '--coff-exports', str(stripped)],
                                   text=True)
    found = set(re.findall(r'Import \{\n  Name: (.+)', info))
    if found != imports:
        sys.exit(f'{name} imports {sorted(found)}; the runtime gives it {sorted(imports)}')
    required = fex_exports(kind)
    exports = set(re.findall(r'^  Name: (.+)$', info, re.M))
    if not required or not required <= exports:
        sys.exit(f'{name} lacks what the runtime asks of it: {sorted(required - exports)}')
    stripped.unlink()
    return data


def pack_fex(build, source, output, experimental=False):
    version = versions()['fex-experimental' if experimental else 'fex']
    name = 'fex-experimental' if experimental else 'fex-carafe'
    output.mkdir(parents=True, exist_ok=True)
    modules = {f'{folder}/{Path(dll).name}': fex_module(Path(build) / dll, kind, imports, output)
               for dll, folder, kind, imports in FEX_DLLS}
    fex = ROOT / 'horizon-wine/fex'
    manifest = {
        'name': name, 'version': version, 'fex': 'FEX-2612.1', 'revision': FEX_REVISION,
        'built_from': subprocess.check_output(['git', '-C', str(ROOT), 'rev-parse', 'HEAD'], text=True).strip(),
        'horizon_patch_sha256': digest((fex / 'horizon-2612.patch').read_bytes()),
        'abi_sha256': {name: digest((fex / name).read_bytes())
                       for name in ('unixlib.h', 'jit_registry.h', 'code_storage.h', 'cache_policy.h')},
        'carafe_patches': patches('fex'),
        'files': {path: digest(data) for path, data in modules.items()},
    }
    if experimental:
        manifest['experimental_patches'] = patches('fex-experimental')
    files = {**modules,
             f'{name}-manifest.json': (json.dumps(manifest, indent=2) + '\n').encode(),
             'licenses/FEX-MIT.txt': (Path(source) / 'LICENSE').read_bytes()}
    return write_archive(output, f'{name}-{version}', files)


def pack_dxvk(build, source, output):
    version = versions()['dxvk']
    files = {}
    listed = {}
    for arch in ('x32', 'x64'):
        for name in DXVK_DLLS:
            component = 'd3d10' if name == 'd3d10core.dll' else name[:-4]
            data = check_image(Path(build) / arch / 'src' / component / name, arch)
            files[f'{arch}/{name}'] = data
            listed[f'{arch}/{name}'] = digest(data)
    manifest = {
        'name': 'dxvk-carafe', 'version': version, 'dxvk': '3.1.1', 'revision': DXVK_REVISION,
        'built_from': subprocess.check_output(['git', '-C', str(ROOT), 'rev-parse', 'HEAD'], text=True).strip(),
        'carafe_patches': patches('dxvk'),
        'files': listed,
    }
    files['dxvk-carafe-manifest.json'] = (json.dumps(manifest, indent=2) + '\n').encode()
    files['licenses/DXVK-zlib.txt'] = (Path(source) / 'LICENSE').read_bytes()
    return write_archive(output, f'dxvk-carafe-{version}', files)


def pack_sarek(build, source, output):
    version = versions()['sarek']
    revision = subprocess.check_output(['git', '-C', str(source), 'rev-parse', 'HEAD'], text=True).strip()
    release = (Path(source) / 'RELEASE').read_text().strip()
    if not version.startswith(release + '-'):
        sys.exit(f'versions.txt: sarek {version} is not a build of the Sarek {release} it was made from')
    files = {}
    listed = {}
    for arch, names in SAREK_DLLS.items():
        for name in names:
            component = 'd3d10' if name == 'd3d10core.dll' else name[:-4]
            data = check_image(Path(build) / arch / 'src' / component / name, arch)
            files[f'{arch}/{name}'] = data
            listed[f'{arch}/{name}'] = digest(data)
    manifest = {
        'name': 'dxvk-sarek', 'version': version, 'sarek': release,
        'repository': SAREK_REPOSITORY, 'revision': revision,
        'built_from': subprocess.check_output(['git', '-C', str(ROOT), 'rev-parse', 'HEAD'], text=True).strip(),
        'files': listed,
    }
    files['dxvk-sarek-manifest.json'] = (json.dumps(manifest, indent=2) + '\n').encode()
    files['licenses/DXVK-Sarek-zlib.txt'] = (Path(source) / 'LICENSE').read_bytes()
    return write_archive(output, f'dxvk-sarek-{version}', files)


def main():
    if len(sys.argv) == 2 and sys.argv[1] in ('fex-version', 'fex-experimental-version', 'dxvk-version',
                                               'sarek-version'):
        print(versions()[sys.argv[1][:-len('-version')]])
        return
    if len(sys.argv) != 5 or sys.argv[1] not in ('fex', 'fex-experimental', 'dxvk', 'sarek'):
        sys.exit(__doc__)
    what, built, source, output = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3]), Path(sys.argv[4])
    if what == 'dxvk':
        pack_dxvk(built, source, output)
    elif what == 'sarek':
        pack_sarek(built, source, output)
    else:
        pack_fex(built, source, output, experimental=what == 'fex-experimental')


if __name__ == '__main__':
    main()
