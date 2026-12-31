"""Functions used to prepare files during build time"""

import os
import shutil
import zipfile


def unpack_data(target, source, env):
    """Atom's prepared shaders go into the folder of the target, which is made anew so that no old files stay."""
    folder = os.path.dirname(str(target[0]))
    shutil.rmtree(folder, ignore_errors=True)
    with zipfile.ZipFile(str(source[0])) as archive:
        archive.extractall(folder)
    os.utime(str(target[0]))
