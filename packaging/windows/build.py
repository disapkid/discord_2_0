"""Pack a deployed, x64 Windows client using NSIS 3 and Python 3."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

def literal(path):
    value = str(path)
    if any(c in value for c in ('"', '\r', '\n', '$', '`')):
        raise ValueError(f'Unsupported character in path {value!r}')
    return value

def manifest(root):
    files = sorted(path for path in root.rglob('*') if path.is_file())
    if not (root / 'Krug.exe').is_file() or not (root / 'platforms/qwindows.dll').is_file():
        raise ValueError('Expected Krug.exe and platforms/qwindows.dll in the deployment folder')
    install, remove, folders = [], [], set()
    for path in files:
        relative = path.relative_to(root)
        if path.is_symlink() or relative.name.lower() == 'uninstall.exe':
            raise ValueError(f'Unexpected file {path}')
        folder = '$INSTDIR'
        for part in relative.parts[:-1]:
            folder += '\\' + literal(part)
            folders.add(folder)
        install += [f'SetOutPath "{folder}"', f'File "{literal(path.as_posix())}"']
        remove += [f'Delete "{folder}\\{literal(path.name)}"']
    for folder in sorted(folders, key=lambda x: (-x.count('\\'), x)):
        remove.append(f'RMDir "{folder}"')
    return '\n'.join(['!macro KRUG_INSTALL', *install, '!macroend',
                      '!macro KRUG_REMOVE', *remove, '!macroend', ''])

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('client', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    client, output = args.client.resolve(), args.output.resolve()
    if client in output.parents or output.suffix.lower() != '.exe':
        parser.error('Choose an output .exe outside the deployed client directory')
    prefix = '/' if os.name == 'nt' else '-'
    with tempfile.TemporaryDirectory() as temp:
        payload = Path(temp).resolve() / 'payload.nsh'
        payload.write_text(manifest(client), encoding='utf-8-sig')
        subprocess.run(['makensis', prefix+'V3', prefix+'INPUTCHARSET', 'UTF8',
                        prefix+'DPAYLOAD='+literal(payload.as_posix()),
                        prefix+'DOUTPUT='+literal(output.as_posix()),
                        str(Path(__file__).resolve().with_name('setup.nsi'))], check=True)

if __name__ == '__main__':
    main()
