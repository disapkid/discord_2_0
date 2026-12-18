"""Verify direct include boundaries in first-party C++ without a configured build."""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]([^">]+)[">]', re.MULTILINE)
SOURCE = {'.cpp', '.mm', '.cc', '.cxx'}
HEADERS = {'.hpp', '.h'}
EXTERNAL = ('Qt', 'Q', 'libav', 'libyuv', 'vpx/', 'sqlite3', 'openssl/', 'httplib', 'nlohmann/',
            'windows.', 'winrt/', 'd3d', 'dxgi', 'pulse/', 'rnnoise', 'sys/', 'netinet/', 'unistd.')
LAYER_DEPS = {
    ('server', 'application'): {'domain', 'application'},
    ('client', 'network'): {'protocol', 'network'},
    ('client', 'protocol'): {'protocol', 'domain'},
    ('client', 'application'): {'application', 'domain', 'protocol', 'audio', 'video', 'platform'},
    ('client', 'video'): {'video', 'domain', 'protocol', 'platform'},
    ('client', 'audio'): {'audio', 'domain'},
}
WIDGETS = ('QtWidgets', 'QDialog', 'QLabel', 'QWidget', 'QApplication', 'QPushButton', 'QMainWindow')


def issues(root):
    for area in ('client', 'server', 'tests'):
        for file in sorted((root / area).rglob('*')):
            if file.suffix not in SOURCE | HEADERS:
                continue
            path = file.relative_to(root)
            if area != 'tests':
                expected = 'src' if file.suffix in SOURCE else 'include'
                if path.parts[1] != expected:
                    yield f'{path} belongs in {area}/{expected}'
            layer = path.parts[2] if len(path.parts) > 2 else None
            for name in INCLUDE.findall(file.read_text(encoding='utf-8')):
                inc = Path(name)
                error = f'{path} includes {name}'
                if inc.suffix in SOURCE or '..' in inc.parts:
                    yield error
                elif layer == 'domain':
                    if name.startswith(EXTERNAL) or (inc.suffix == '.hpp' and inc.parts[0] != 'domain'):
                        yield error
                elif (area, layer) in LAYER_DEPS:
                    if inc.suffix == '.hpp' and inc.parts[0] not in LAYER_DEPS[area, layer] | {'nlohmann'}:
                        yield error
                    elif area == 'server' and name.startswith(('httplib', 'sqlite3', 'openssl/', 'sys/')):
                        yield error
                    elif area == 'client' and name.startswith(WIDGETS):
                        yield error


if __name__ == '__main__':
    violations = list(issues(ROOT))
    if violations:
        print(*violations, sep='\n', file=sys.stderr)
        sys.exit(1)
    print('Header layout and direct C++ dependency checks passed')
