"""Functions used to generate source files during build time"""

import os
import shutil
import subprocess
import zipfile


def make_debug_mingw(target, source, env):
    dst = str(target[0])
    # Force separate debug symbols if executable size is larger than 1.9 GB.
    if env["separate_debug_symbols"] or os.stat(dst).st_size >= 2040109465:
        subprocess.run([env["OBJCOPY"], "--only-keep-debug", dst, f"{dst}.debugsymbols"], check=True)
        subprocess.run([env["STRIP"], "--strip-debug", "--strip-unneeded", dst], check=True)
        subprocess.run([env["OBJCOPY"], f"--add-gnu-debuglink={dst}.debugsymbols", dst], check=True)


def unpack_atom_data(target, source, env):
    """Atom's prepared shaders go into the folder of the target, which is made anew so that no old files stay."""
    folder = os.path.dirname(str(target[0]))
    shutil.rmtree(folder, ignore_errors=True)
    with zipfile.ZipFile(str(source[0])) as archive:
        archive.extractall(folder)
    os.utime(str(target[0]))
