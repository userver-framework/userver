import ast
from collections.abc import Iterator
import importlib.util
import itertools
import json
from pathlib import Path
import sys
import traceback
import types

import pytest

if __package__:
    from .gen_gdb_printers_tests import _top
else:
    from gen_gdb_printers_tests import _top

UTASK_GDB_SCRIPT_FUNCTION_PREFIX = ('scripts/gdb/pretty_printers/cmd/utask/cmd.py', 'utask_')
UNIVERSAL_GDB_SCRIPT_FUNCTION_PREFIXES = (
    ('scripts/gdb/pretty_printers/formats/json/printers.py', 'formats_json_'),
    ('scripts/gdb/pretty_printers/formats/yaml/printers.py', 'formats_yaml_'),
    ('scripts/gdb/pretty_printers/utils/fast_pimpl_printers.py', 'utils_fast_pimpl_'),
)


def get_source_path(path: str) -> Path:
    try:
        import yatest.common as yc

        return Path(yc.source_path(f'taxi/uservices/userver/{path}'))
    except ImportError:
        return Path(__file__).resolve().parents[3] / path


def test_test_command_preserves_runtime_error(capsys, monkeypatch):
    gdb = types.ModuleType('gdb')
    executed_commands = []
    gdb.execute = executed_commands.append
    monkeypatch.setitem(sys.modules, 'gdb', gdb)

    namespace = {}
    exec(_top.removesuffix('try:\n'), namespace)
    test_command = namespace['TEST_COMMAND']("raise AssertionError('original failure')")
    test_command.bp = types.SimpleNamespace(location='test.cpp:1')
    test_command()

    output = capsys.readouterr()
    assert 'Error: command execution failed:\n0: raise AssertionError' in output.err
    assert 'AssertionError: original failure' in output.out
    assert 'NameError' not in output.out + output.err
    assert executed_commands == ['quit 1']


def _assert_embedded_script_function_prefixes(script_path, function_prefix):
    source_path = get_source_path(script_path)
    module = ast.parse(source_path.read_text(encoding='utf-8'), filename=str(source_path))
    function_names = [node.name for node in module.body if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef))]

    assert function_names
    assert len(function_names) == len(set(function_names)), function_names
    assert all(name.startswith(function_prefix) for name in function_names), function_names


def test_utask_embedded_script_function_prefixes():
    _assert_embedded_script_function_prefixes(*UTASK_GDB_SCRIPT_FUNCTION_PREFIX)


@pytest.mark.parametrize(('script_path', 'function_prefix'), UNIVERSAL_GDB_SCRIPT_FUNCTION_PREFIXES)
def test_universal_embedded_script_function_prefixes(script_path, function_prefix):
    _assert_embedded_script_function_prefixes(script_path, function_prefix)


def test_utask_skips_missing_context_frame(capsys):
    task_type = object()
    task = types.SimpleNamespace(type=task_type)
    selected = []

    class Frame:
        def __init__(self, context, older=None, name='userver::engine::impl::TaskContext::CoroFunc'):
            self.context = context
            self._older = older
            self._name = name

        def name(self):
            return self._name

        def select(self):
            selected[:] = [self]

        def older(self):
            return self._older

        def block(self):
            return self

        def read_var(self, name, block):
            assert name == 'context' and block is self
            if self.context is None:
                raise ValueError("Variable 'context' not found.")
            return self.context

        def level(self):
            return 0

        def is_valid(self):
            return True

    outer = Frame(task)
    inline = Frame(None, outer)
    original = Frame(None, inline, 'worker')
    original.select()
    gdb = types.SimpleNamespace(
        Frame=object,
        Value=object,
        selected_frame=lambda: selected[0],
        lookup_symbol=lambda name, block: (block.context, False),
    )
    source = get_source_path('scripts/gdb/pretty_printers/cmd/utask/cmd.py')
    classes = {node.name: node for node in ast.parse(source.read_text()).body if isinstance(node, ast.ClassDef)}
    method = next(
        node
        for node in classes['UtaskTasks'].body
        if isinstance(node, ast.FunctionDef) and node.name == '_get_task_from_stacktrace'
    )
    method.decorator_list = []
    context = {
        'gdb': gdb,
        'traceback': traceback,
        'USERVER_NAMESPACE': 'userver::',
        'TaskContext': types.SimpleNamespace(_native_type=lambda: types.SimpleNamespace(pointer=lambda: task_type)),
    }
    definitions = [classes['SafeFrame'], classes['UtaskFrameGuard'], method]
    exec(compile(ast.Module(body=definitions, type_ignores=[]), str(source), 'exec'), context)

    assert context['_get_task_from_stacktrace']() is task
    assert selected == [original]
    output = capsys.readouterr()
    assert output.out == output.err == ''


def test_utask_lists_tasks_when_cache_register_is_unavailable():
    class GdbError(Exception):
        pass

    class UnavailableRegister:
        def __int__(self):
            raise GdbError('value is not available')

    frame = types.SimpleNamespace(
        architecture=lambda: types.SimpleNamespace(registers=lambda group: ('unavailable',)),
        read_register=lambda register: UnavailableRegister(),
    )
    gdb = types.SimpleNamespace(error=GdbError, selected_frame=lambda: frame)
    source = get_source_path('scripts/gdb/pretty_printers/cmd/utask/cmd.py')
    tasks_class = next(
        node
        for node in ast.parse(source.read_text()).body
        if isinstance(node, ast.ClassDef) and node.name == 'UtaskTasks'
    )
    method = next(node for node in tasks_class.body if isinstance(node, ast.FunctionDef) and node.name == 'get_all')
    namespace = {'gdb': gdb, 'Iterator': Iterator, 'TaskContext': object, 'itertools': itertools}
    exec(compile(ast.Module(body=[method], type_ignores=[]), str(source), 'exec'), namespace)

    suspended_task = object()
    running_task = object()
    tasks = types.SimpleNamespace(
        _cached_state_hash=None,
        _cached_tasks=[],
        _successfully_cached=False,
        _get_all_suspended=lambda: iter((suspended_task,)),
        _get_all_running=lambda: iter((running_task,)),
    )

    assert list(namespace['get_all'](tasks)) == [suspended_task, running_task]


@pytest.mark.parametrize('namespace', ['', 'userver::', 'custom::v1::'])
def test_embedded_namespace_without_debug_symbols(tmp_path, monkeypatch, namespace):
    generator_path = get_source_path('scripts/gdb/gen_gdb_printers.py')
    spec = importlib.util.spec_from_file_location('gen_gdb_printers', generator_path)
    generator = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(generator)

    script = tmp_path / 'printer.py'
    script.write_text(f'assert USERVER_NAMESPACE == {namespace!r}\n', encoding='utf-8')
    header = tmp_path / 'printer.hpp'
    generator.generate(str(header), str(script), namespace)

    payload_lines = []
    for line in header.read_text(encoding='utf-8').splitlines():
        if line.startswith('    ".ascii '):
            assembly = json.loads(line.strip())
            if assembly.startswith('.ascii "\\4gdb.'):
                continue
            payload_lines.append(json.loads(assembly[len('.ascii ') :].strip()))
    payload = ''.join(payload_lines)
    gdb = types.ModuleType('gdb')
    printing = types.ModuleType('gdb.printing')
    gdb.printing = printing
    monkeypatch.setitem(sys.modules, 'gdb', gdb)
    monkeypatch.setitem(sys.modules, 'gdb.printing', printing)
    exec(payload, {})
