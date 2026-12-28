"""Apply the diagnostic bench's Nodus policies to a saved canvas."""
from ctypes import CDLL, Structure, POINTER, byref, c_void_p, c_int32, c_uint32, c_float, c_char, c_char_p
from pathlib import Path
import os
import shlex
import sys

if len(sys.argv) < 5:
    raise SystemExit("apply_bench_policy.py INPUT.canvas OUTPUT.canvas SCENE.sdl.txt NODUS_HEADLESS_LIBRARY [DLL_DIRECTORY ...]")
library = Path(sys.argv[4]).resolve(strict=True)
dlls = ([os.add_dll_directory(str(directory))
         for directory in (library.parent, *(Path(arg).resolve(strict=True) for arg in sys.argv[5:]))]
        if os.name == "nt" else [])
lib = CDLL(str(library))

class Edge(Structure):
    _fields_ = [(name, c_int32) for name in ('a_module','a_contact','b_module','b_contact')]

class Fifo(Structure):
    _fields_ = [(name, c_int32) for name in ('token_bytes','slots','top_k','type_id','layout','dtype','backend_type')]

class Contract(Structure):
    _fields_ = [('fifo', Fifo), ('delay', c_int32), ('on_change', c_int32), ('sparse', c_int32),
                ('sparse_accumulate', c_int32), ('sparse_threshold', c_float), ('order', c_int32),
                ('plugged', c_int32), ('medium', c_char * 32), ('given', c_uint32), ('empty', c_int32)]

def bind(name, result, *args):
    fn = getattr(lib, 'nodus_headless_' + name)
    fn.restype = result
    fn.argtypes = args
    return fn

create = bind('create', c_void_p)
destroy = bind('destroy', None, c_void_p)
load = bind('load_file', c_int32, c_void_p, c_char_p)
save = bind('save_file', c_int32, c_void_p, c_char_p)
find = bind('find_place', c_int32, c_void_p, c_char_p, POINTER(c_void_p))
count = bind('get_edge_count', c_int32, c_void_p)
edge = bind('get_edge', c_int32, c_void_p, c_int32, POINTER(Edge), POINTER(c_int32))
get_contract = bind('get_edge_contract', c_int32, c_void_p, c_int32, POINTER(Contract))
set_contract = bind('set_edge_contract', c_int32, c_void_p, c_int32, POINTER(Contract))
mode = bind('set_module_exec_mode', c_int32, c_void_p, c_int32, c_int32)

source, destination, scene = map(Path, sys.argv[1:4])
if source.resolve() == destination.resolve():
    raise SystemExit("The output must be a separate saved canvas.")

declarations = [shlex.split(line) for line in scene.read_text(encoding='utf-8').splitlines()
                if line.startswith(('map_bench ', 'map_bnc_jack '))]
bench_path, = [record[2] for record in declarations if record[:2] == ['map_bench', 'diagnostic-instruments']]
machines = {}
for line in Path(bench_path).read_text(encoding='utf-8').splitlines():
    if line.startswith('machine '):
        _, name, kind, path = line.split(maxsplit=3)
        machines[name] = [row.split()[1] for row in Path(path).read_text(encoding='utf-8').splitlines() if row.startswith('input ')]

graph = create()
try:
    assert load(graph, os.fsencode(sys.argv[1])), 'load'
    canvas = c_void_p()
    receiver_ports = set()
    for record in declarations:
        if record[:2] != ['map_bnc_jack', 'diagnostic-instruments'] or record[4] != 'in':
            continue
        machine, socket = record[2:4]
        module = find(graph, f'@diagnostic-instruments/{machine}'.encode(), byref(canvas))
        assert module >= 0, machine
        receiver_ports.add((module, machines[machine].index(socket)))
    found = set()
    for index in range(count(canvas)):
        item = Edge()
        assert edge(canvas, index, byref(item), byref(c_int32())), index
        target = item.b_module, item.b_contact
        if target not in receiver_ports:
            continue
        contract = Contract()
        assert get_contract(canvas, index, byref(contract)), index
        if contract.fifo.slots != 4:
            raise ValueError(f"BNC receiver {target} needs the existing four-slot FIFO.")
        contract.fifo.top_k = 3
        assert set_contract(canvas, index, byref(contract)), index
        found.add(target)
    assert found == receiver_ports, receiver_ports - found
    generator = find(graph, b'@diagnostic-instruments/three-tone', byref(canvas))
    assert generator >= 0 and mode(canvas, generator, 0), 'generator scheduled policy'
    assert save(graph, os.fsencode(sys.argv[2])), 'save'
    print(f'Configured {len(found)} BNC input FIFO contracts and sequential execution for the generator.')
finally:
    destroy(graph)
