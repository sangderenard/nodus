"""Terminal banner for a Nodus console row."""

import os
import shutil
import sys


def _ansi():
    if not sys.stdout.isatty() or 'NO_COLOR' in os.environ or os.environ.get('TERM') == 'dumb':
        return False
    if os.name != 'nt':
        return True
    import ctypes
    from ctypes import wintypes

    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.GetStdHandle.argtypes = [wintypes.DWORD]
    kernel.GetStdHandle.restype = wintypes.HANDLE
    kernel.GetConsoleMode.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
    kernel.SetConsoleMode.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    output = kernel.GetStdHandle(-11)
    mode = wintypes.DWORD()
    return bool(kernel.GetConsoleMode(output, ctypes.byref(mode)) and
                kernel.SetConsoleMode(output, mode.value | 4))


def terminal_header(title, subtitle):
    columns = min(shutil.get_terminal_size((64, 24)).columns, 68)
    if columns < 24:
        return title[:columns]
    width = columns - 4
    rule = '+' + '-' * (columns - 2) + '+'
    color = _ansi()
    title = title[:width].ljust(width)
    if color:
        title = '\x1b[1;96m' + title + '\x1b[0m'
    return '\n'.join((rule, '| ' + title + ' |', '| ' + subtitle[:width].ljust(width) + ' |', rule))
