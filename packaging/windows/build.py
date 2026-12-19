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
    for name in ('livekit.dll', 'livekit_ffi.dll', 'licenses/LiveKit.txt'):
        if not (root / name).is_file():
            raise ValueError(f'В каталоге клиента отсутствует {name}')
    install, remove, folders = [], [], set()
    paths = []
    for path in files:
        relative = path.relative_to(root)
        if path.is_symlink() or relative.name.lower() == 'uninstall.exe':
            raise ValueError(f'Unexpected file {path}')
        parts = [literal(part) for part in relative.parts]
        for i in range(1, len(parts)):
            folders.add('\\'.join(parts[:i]))
        folder = '\\'.join(['$INSTDIR', *parts[:-1]])
        name = '\\'.join(parts)
        paths.append(name)
        install += [f'SetOutPath "{folder}"', 'IfErrors stageFailed',
                    f'File "{literal(path)}"', 'IfErrors stageFailed']
        remove.append(f'Delete "$INSTDIR\\{name}"')
    for folder in sorted(folders, key=lambda x: (-x.count('\\'), x)):
        remove.append(f'RMDir "$INSTDIR\\{folder}"')
    # Keep the executable unavailable during the swap. Restore it last on rollback.
    paths.remove('Krug.exe')
    paths.append('Uninstall.exe')
    prepare = [f'!insertmacro PrepareFolder "{folder}"' for folder in sorted(folders)]
    replace = [f'!insertmacro ReplaceFile "{name}"' for name in paths]
    restore = [f'!insertmacro RestoreFile "{name}"' for name in reversed(paths)]
    return '\n'.join(['!macro KRUG_INSTALL', *install, '!macroend',
                      '!macro KRUG_PREPARE', *prepare, '!macroend',
                      '!macro KRUG_REPLACE', *replace, '!macroend',
                      '!macro KRUG_RESTORE', *restore, '!macroend',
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
        # The Windows NSIS preprocessor resolves !include using native paths.
        subprocess.run(['makensis', prefix+'V3', prefix+'INPUTCHARSET', 'UTF8',
                        prefix+'DPAYLOAD='+literal(payload),
                        prefix+'DOUTPUT='+literal(output),
                        str(Path(__file__).resolve().with_name('setup.nsi'))], check=True)

if __name__ == '__main__':
    main()
