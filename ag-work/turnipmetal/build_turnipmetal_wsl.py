#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build TurnipMetal.bundle + libAdrenoCompiler.dylib (arm64e, 4 KiB pages) on WSL2 for OPD2513 (Adreno 840).

Runs entirely inside isolated ~/unixnu-opd2513/ag-work/turnipmetal/ without touching any Codex workspace files.
Uses host Ubuntu LLVM 21.1.8 (/usr/lib/llvm-21/bin, including host llvm-tblgen), Darwin cctools ld64,
MacOSX26.5.sdk, Meson/Ninja from ~/unixnu-opd2513/metal/venv, and rcodesign + ag_sign_verify.py.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tomllib
import urllib.request

AG_ROOT = Path(__file__).resolve().parents[1]
PATCH_DIR = Path(__file__).resolve().parent / 'patches'
VERIFY_PY = AG_ROOT / 'scripts/ag_sign_verify.py'
TURNIPMETAL_COMMIT = '13d1782c909ceb9c2be45ab45d6e3fd8f5826193'
LLVM_LIBRARIES = (
    'BitReader', 'ScalarOpts', 'TransformUtils', 'Analysis', 'ProfileData',
    'Core', 'Remarks', 'BitstreamReader', 'BinaryFormat', 'TargetParser',
    'Support', 'Demangle',
)
DEPLOYMENT = '26.0'


def run(*args, **kwargs):
    return subprocess.run([str(a) for a in args], check=True, **kwargs)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def unpack_llvm(tm_repo: Path, inputs: Path, llvm_root: Path) -> str:
    pin = tomllib.loads((tm_repo / 'pins/metal-compiler.lock.toml').read_text())['llvm']
    inputs.mkdir(parents=True, exist_ok=True)
    llvm_root.mkdir(parents=True, exist_ok=True)
    for name, expected_sha in pin['sha256'].items():
        tree = llvm_root / name
        stamp = llvm_root / f'{name}.sha256'
        if stamp.is_file() and stamp.read_text().strip() == expected_sha and tree.is_dir():
            continue
        archive = inputs / f'{name}-{pin["version"]}.src.tar.xz'
        if not archive.is_file() or sha256_file(archive) != expected_sha:
            url = pin['url'].format(name=name)
            print(f'[turnipmetal-wsl] downloading {url}', flush=True)
            partial = archive.with_suffix(archive.suffix + '.partial')
            run('curl', '-fsSL', '--retry', '5', '--retry-delay', '2', '--retry-all-errors', '-o', partial, url)
            if sha256_file(partial) != expected_sha:
                partial.unlink(missing_ok=True)
                raise SystemExit(f'SHA-256 mismatch for {archive.name}')
            partial.replace(archive)
        shutil.rmtree(tree, ignore_errors=True)
        tree.mkdir(parents=True)
        print(f'[turnipmetal-wsl] unpacking {archive.name}', flush=True)
        run('tar', '-xJf', archive, '-C', tree, '--strip-components=1')
        stamp.write_text(expected_sha + '\n')
    return pin['version']


def write_darwin_cross(path: Path, llvm_bin: Path, ld: Path, sdk: Path, ccache: str | None) -> Path:
    flags = ['-target', 'arm64e-apple-macos14.0', '-isysroot', str(sdk), '-fstack-protector-strong']
    def tool(name: str):
        p = str(llvm_bin / name)
        return [ccache, p] if ccache else [p]
    text = (
        '[binaries]\n'
        f"c = {tool('clang')!r}\n"
        f"cpp = {tool('clang++')!r}\n"
        f"objc = {tool('clang')!r}\n"
        f"ar = {str(llvm_bin / 'llvm-ar')!r}\n"
        "pkg-config = '/usr/bin/false'\n"
        "[host_machine]\n"
        "system = 'darwin'\n"
        "cpu_family = 'aarch64'\n"
        "cpu = 'arm64'\n"
        "endian = 'little'\n"
        "[properties]\n"
        "needs_exe_wrapper = true\n"
        "[built-in options]\n"
        f"c_args = {flags!r}\n"
        f"c_link_args = {[*flags, '--ld-path=' + str(ld), '-Wl,-no_adhoc_codesign']!r}\n"
        f"cpp_args = {flags!r}\n"
        f"cpp_link_args = {[*flags, '--ld-path=' + str(ld), '-Wl,-no_adhoc_codesign']!r}\n"
        f"objc_args = {flags!r}\n"
        f"objc_link_args = {[*flags, '--ld-path=' + str(ld), '-Wl,-no_adhoc_codesign']!r}\n"
    )
    if not path.is_file() or path.read_text() != text:
        path.write_text(text)
    return path


def main():
    base = Path.home() / 'unixnu-opd2513'
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--repo', type=Path, default=base / 'ag-work/turnipmetal/repo')
    parser.add_argument('--work', type=Path, default=base / 'ag-work/turnipmetal/work')
    parser.add_argument('--inputs', type=Path, default=base / 'ag-work/turnipmetal/inputs')
    parser.add_argument('--jobs', default=str(min(os.cpu_count() or 4, 12)))
    args = parser.parse_args()

    tm = args.repo.resolve()
    work = args.work.resolve()
    inputs = args.inputs.resolve()
    jobs = str(args.jobs)
    work.mkdir(parents=True, exist_ok=True)
    inputs.mkdir(parents=True, exist_ok=True)

    llvm_bin = Path('/usr/lib/llvm-21/bin')
    ld = base / 'metal/darwin/bin/ld'
    rcodesign = base / 'metal/bin/rcodesign'
    sdk = base / 'apple-sdk/unpacked/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk'
    venv_bin = base / 'metal/venv/bin'
    ccache = shutil.which('ccache')

    glsl_bin = base / 'metal/glsl/usr/bin'
    for p in (llvm_bin / 'clang++', llvm_bin / 'llvm-tblgen', ld, rcodesign, sdk / 'SDKSettings.json', venv_bin / 'meson', glsl_bin / 'glslangValidator'):
        if not p.exists():
            raise SystemExit(f'Missing required WSL2 tool/SDK path: {p}')

    sdk_ver = '26.5'
    print(f'[turnipmetal-wsl] llvm={llvm_bin} sdk={sdk} ({sdk_ver}) ld={ld} ccache={ccache} jobs={jobs}', flush=True)

    os.environ['PATH'] = f'{venv_bin}:{glsl_bin}:{llvm_bin}:{os.environ.get("PATH", "")}'
    os.environ['PKG_CONFIG'] = '/usr/bin/false'
    os.environ['PYTHONDONTWRITEBYTECODE'] = '1'
    os.environ['PYTHONHASHSEED'] = '1'
    os.environ['ZERO_AR_DATE'] = '1'
    os.environ['JOBS'] = jobs
    os.environ['TOOLCHAIN'] = f'wsl-llvm21-{sha256_file(sdk / "SDKSettings.json")[:12]}'

    # Ensure patched TurnipMetal tree is ready
    if '0x44050a31' not in (tm / 'shader_abi.h').read_text(encoding='utf-8'):
        raise SystemExit('TurnipMetal repo is not patched for Adreno 840 (0x44050a31)! Run prepare_repo.sh first.')
    if 'Hardened VM16K cache attribute guard' not in (tm / 'kernel/GpuCache.cpp').read_text(encoding='utf-8'):
        raise SystemExit('TurnipMetal repo does not have hardened VM16K GpuCache.cpp patch!')

    sys.path.insert(0, str(tm / 'tools'))
    sys.dont_write_bytecode = True
    import metal_backend as mb
    import metal_driver as md

    mb.LLVM = llvm_bin
    mb.LINKER = str(ld)
    md.LLVM = llvm_bin
    md.LD = str(ld)
    md.SDK = str(sdk)
    md.SDK_VERSION = sdk_ver
    md.DEPLOYMENT = DEPLOYMENT

    # 1. Fetch & prepare pinned Mesa (410402205e4a...)
    backend_out = work / 'backend'
    backend_out.mkdir(parents=True, exist_ok=True)
    mesa_store = inputs / 'mesa.git'
    mesa_tree = backend_out / 'mesa'
    print(f'[turnipmetal-wsl] fetching pinned Mesa {mb.PIN["commit"][:12]}...', flush=True)
    mb.fetch(mesa_store, local=base / 'metal/mesa')
    print('[turnipmetal-wsl] preparing patched Mesa tree...', flush=True)
    mb.prepare(mesa_store, mesa_tree)

    # 2. Build host compiler + builtin_shaders.h
    release = ['buildtype=release', 'b_ndebug=true']
    checked = ['buildtype=debugoptimized']
    without_kernel = 'freedreno-kmds=wsl'
    print('[turnipmetal-wsl] building host Mesa Turnip compiler...', flush=True)
    host = mb.Build(mesa_tree, backend_out / 'build-host-compiler', [without_kernel, *checked], jobs=jobs)
    host_lib = host.archive(backend_out / 'host-compiler/libturnip.a', vulkan=False)
    builtin_hdr = mb.builtin_shaders(host, host_lib, backend_out, sanitize=False)
    print(f'[turnipmetal-wsl] generated {builtin_hdr}', flush=True)

    # 3. Cross-build arm64e Mesa compiler & driver archives
    cross = write_darwin_cross(backend_out / 'darwin.cross', llvm_bin, ld, sdk, ccache)
    print('[turnipmetal-wsl] building arm64e Mesa Turnip compiler archive...', flush=True)
    compiler_build = mb.Build(mesa_tree, backend_out / 'build-compiler', [without_kernel, *release], cross, jobs)
    compiler_lib = compiler_build.archive(backend_out / 'compiler/libturnip.a', vulkan=False)
    (backend_out / 'compiler/flags').write_text(compiler_build.flags())

    print('[turnipmetal-wsl] building arm64e Mesa Turnip backend archive...', flush=True)
    driver_build = mb.Build(
        mesa_tree,
        backend_out / 'build-driver',
        ['freedreno-kmds=darwin', f'turnip-builtin-shaders={builtin_hdr}', *release],
        cross,
        jobs,
    )
    adreno_lib = driver_build.archive(backend_out / 'driver/libadreno.a', vulkan=True)
    (backend_out / 'driver/flags').write_text(f'-isystem{mesa_tree / "include"}\n')
    print(f'[turnipmetal-wsl] built {compiler_lib.name} ({compiler_lib.stat().st_size} B), {adreno_lib.name} ({adreno_lib.stat().st_size} B)', flush=True)

    # 4. Build LLVM 21.1.8 bitcode-reader static libs for arm64e-apple-macos26.0 (using host /usr/lib/llvm-21/bin/llvm-tblgen!)
    comp_out = work / 'compiler'
    comp_out.mkdir(parents=True, exist_ok=True)
    llvm_src_root = comp_out / 'llvm'
    llvm_ver = unpack_llvm(tm, inputs, llvm_src_root)
    llvm_build_dir = comp_out / 'llvm-build'
    target = ['-target', f'arm64e-apple-macos{DEPLOYMENT}', '-isysroot', str(sdk), '-fstack-protector-strong']
    cmake_opts = dict(
        CMAKE_SYSTEM_NAME='Darwin',
        CMAKE_SYSTEM_PROCESSOR='arm64',
        CMAKE_CROSSCOMPILING='ON',
        CMAKE_OSX_SYSROOT=str(sdk),
        CMAKE_BUILD_TYPE='MinSizeRel',
        CMAKE_C_COMPILER=str(llvm_bin / 'clang'),
        CMAKE_CXX_COMPILER=str(llvm_bin / 'clang++'),
        CMAKE_ASM_COMPILER=str(llvm_bin / 'clang'),
        CMAKE_AR=str(llvm_bin / 'llvm-ar'),
        CMAKE_RANLIB=str(llvm_bin / 'llvm-ranlib'),
        CMAKE_C_FLAGS=' '.join(target),
        CMAKE_CXX_FLAGS=' '.join(target),
        CMAKE_TRY_COMPILE_TARGET_TYPE='STATIC_LIBRARY',
        LLVM_NATIVE_TOOL_DIR=str(llvm_bin),
        LLVM_TABLEGEN=str(llvm_bin / 'llvm-tblgen'),
        LLVM_HOST_TRIPLE='arm64e-apple-darwin25',
        LLVM_TARGETS_TO_BUILD='',
        LLVM_BUILD_TOOLS='OFF',
        LLVM_INCLUDE_TESTS='OFF',
        LLVM_INCLUDE_UTILS='OFF',
        LLVM_INCLUDE_EXAMPLES='OFF',
        LLVM_INCLUDE_BENCHMARKS='OFF',
        LLVM_INCLUDE_DOCS='OFF',
        LLVM_ENABLE_ZLIB='OFF',
        LLVM_ENABLE_ZSTD='OFF',
        LLVM_ENABLE_LIBXML2='OFF',
        LLVM_ENABLE_LIBEDIT='OFF',
        LLVM_ENABLE_LIBPFM='OFF',
        LLVM_ENABLE_ASSERTIONS='OFF',
        LLVM_ENABLE_CRASH_OVERRIDES='OFF',
        LLVM_ENABLE_BACKTRACES='OFF',
    )
    if ccache:
        cmake_opts['CMAKE_C_COMPILER_LAUNCHER'] = ccache
        cmake_opts['CMAKE_CXX_COMPILER_LAUNCHER'] = ccache
    archives = [p.read_text().strip() for p in sorted(llvm_src_root.glob('*.sha256'))]
    stamp = llvm_build_dir / 'options'
    wanted = '\n'.join([os.environ['TOOLCHAIN'], *archives, *(f'{k}={v}' for k, v in cmake_opts.items())])
    if not stamp.is_file() or stamp.read_text() != wanted:
        shutil.rmtree(llvm_build_dir, ignore_errors=True)
        llvm_build_dir.mkdir(parents=True)
        run('cmake', '-G', 'Ninja', '-S', llvm_src_root / 'llvm', '-B', llvm_build_dir,
            *(f'-D{k}={v}' for k, v in cmake_opts.items()))
        stamp.write_text(wanted)
    print(f'[turnipmetal-wsl] building LLVM {llvm_ver} bitcode reader libraries...', flush=True)
    run('ninja', '-C', llvm_build_dir, '-j' + jobs, *('LLVM' + n for n in LLVM_LIBRARIES))
    llvm_libs = [llvm_build_dir / f'lib/libLLVM{n}.a' for n in LLVM_LIBRARIES]

    # 5. Compile compiler/*.cpp -> libMetalCompiler.dylib
    comp_objs_dir = comp_out / 'objects'
    comp_objs_dir.mkdir(exist_ok=True)
    turnip_flags = [f for f in (backend_out / 'compiler/flags').read_text().splitlines() if f]
    comp_includes = [f'-isystem{llvm_src_root / "llvm/include"}', f'-isystem{llvm_build_dir / "include"}']
    comp_flags = [*target, '-std=c++20', '-O2', '-fno-rtti', '-fvisibility=hidden', '-Wall', '-Werror',
                  *turnip_flags, *comp_includes]
    comp_prefix = [ccache, str(llvm_bin / 'clang++')] if ccache else [str(llvm_bin / 'clang++')]
    comp_sources = sorted((tm / 'compiler').glob('*.cpp'))
    pairs = [(s, comp_objs_dir / (s.stem + '.o')) for s in comp_sources]
    print(f'[turnipmetal-wsl] compiling {len(pairs)} shader compiler units...', flush=True)
    with ThreadPoolExecutor(int(jobs)) as pool:
        list(pool.map(lambda p: run(*comp_prefix, *comp_flags, '-c', p[0], '-o', p[1]), pairs))
    comp_objs = [o for _, o in pairs]
    plugin = comp_out / 'libMetalCompiler.dylib'
    run(
        ld, '-dylib', '-arch', 'arm64e', '-no_adhoc_codesign',
        '-platform_version', 'macos', DEPLOYMENT, sdk_ver,
        '-syslibroot', sdk, '-dead_strip', '-S', '-x',
        '-install_name', '@rpath/libAdrenoCompiler.dylib',
        '-exported_symbol', '_MTLCompiler*',
        '-o', plugin, *comp_objs, compiler_lib, *llvm_libs,
        '-lc++', '-lz', '-lSystem',
    )
    print(f'[turnipmetal-wsl] linked {plugin.name} ({plugin.stat().st_size} B)', flush=True)

    # 6. Compile driver/**/*.mm -> TurnipMetal bundle executable
    drv_out = work / 'driver'
    drv_out.mkdir(parents=True, exist_ok=True)
    md.FLAGS = [
        '-target', f'arm64e-apple-macos{DEPLOYMENT}', '-isysroot', str(sdk),
        '-std=c++20', '-O2', '-fobjc-arc', '-fno-exceptions',
        '-fvisibility=hidden', '-fstack-protector-strong', '-Wall', '-Werror',
    ]
    print('[turnipmetal-wsl] compiling Metal driver Objective-C++ units...', flush=True)
    drv_objs = md.compile_units(mesa_tree / 'include', drv_out / 'objects')
    drv_exe = drv_out / 'TurnipMetal'
    md.link(drv_objs, [adreno_lib], drv_out / 'frameworks', drv_exe, '-no_adhoc_codesign', '-S')
    print(f'[turnipmetal-wsl] linked {drv_exe.name} ({drv_exe.stat().st_size} B)', flush=True)

    # 7. Assemble TurnipMetal.bundle & ad-hoc sign with rcodesign (SHA-256 / 4 KiB pages)
    bundle = work / 'TurnipMetal.bundle'
    shutil.rmtree(bundle, ignore_errors=True)
    contents = bundle / 'Contents'
    macos_dir = contents / 'MacOS'
    res_dir = contents / 'Resources'
    macos_dir.mkdir(parents=True)
    res_dir.mkdir(parents=True)
    shutil.copyfile(tm / 'driver/Info.plist', contents / 'Info.plist')
    (contents / 'Info.plist').chmod(0o644)
    shutil.copyfile(drv_exe, macos_dir / 'TurnipMetal')
    (macos_dir / 'TurnipMetal').chmod(0o755)
    shutil.copyfile(plugin, res_dir / 'libAdrenoCompiler.dylib')
    (res_dir / 'libAdrenoCompiler.dylib').chmod(0o755)
    (res_dir / 'compiler.identity').write_bytes(md.compiler_identity(plugin))
    (res_dir / 'compiler.identity').chmod(0o644)

    bundle_info = plistlib.loads((contents / 'Info.plist').read_bytes())
    bundle_id = bundle_info['CFBundleIdentifier']
    # rcodesign bundle signing seals nested Mach-O dylibs using their stem identifier ('libAdrenoCompiler'),
    # matching upstream TurnipMetal tools/metal_driver.py.
    compiler_id = 'libAdrenoCompiler'

    run(rcodesign, '--config-file', '/dev/null', 'sign', '--digest', 'sha256',
        res_dir / 'libAdrenoCompiler.dylib')
    run(rcodesign, '--config-file', '/dev/null', 'sign', '--digest', 'sha256', bundle)

    # 8. Strict 4 KiB Mach-O + CodeResources verification
    comp_meta = json.loads(subprocess.check_output(
        [sys.executable, str(VERIFY_PY), 'dylib', str(res_dir / 'libAdrenoCompiler.dylib'), compiler_id],
        text=True,
    ))
    bndl_meta = json.loads(subprocess.check_output(
        [sys.executable, str(VERIFY_PY), 'bundle', str(bundle), bundle_id],
        text=True,
    ))
    for mach_path in (macos_dir / 'TurnipMetal', res_dir / 'libAdrenoCompiler.dylib'):
        print(f'[turnipmetal-wsl] imports for {mach_path.name}:', flush=True)
        run(llvm_bin / 'llvm-otool', '-L', mach_path)
    meta = {
        'turnipmetal_commit': TURNIPMETAL_COMMIT,
        'chip_id': '0x44050a31',
        'mesa_commit': mb.PIN['commit'],
        'llvm_version': llvm_ver,
        'pagesize': 4096,
        'hardware_tested': False,
        'bundle': bndl_meta,
        'compiler': comp_meta,
    }
    (work / 'TurnipMetal.verified.json').write_text(json.dumps(meta, indent=2) + '\n', encoding='utf-8')
    print('[turnipmetal-wsl] PASS VERIFIED:', json.dumps(meta, indent=2), flush=True)


if __name__ == '__main__':
    main()
