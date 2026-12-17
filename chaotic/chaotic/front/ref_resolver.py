import collections
from collections.abc import Iterator
from typing import Any

from chaotic import error
from chaotic.front import types


class ResolverError(Exception):
    pass


def iter_schema_items(data: dict[str, Any]) -> Iterator[tuple[str, Any]]:
    for key, value in data.items():
        # Array elements in a default are instance data, even when they contain "$ref".
        if key != 'default' or data.get('type') != 'array':
            yield key, value


def sort_dfs(nodes: set[str], edges: dict[str, list[str]]) -> list[str]:
    visited = set()
    visiting: list[str] = []
    sorted_nodes = []

    def do_node(node: str):
        if node in visiting:
            raise ResolverError('$ref cycle: ' + ', '.join(visiting))
        if node in visited:
            return

        visited.add(node)
        visiting.append(node)
        for subnode in edges[node]:
            do_node(subnode)

        visiting.pop()
        sorted_nodes.append(node)

    for node in sorted(nodes):
        do_node(node)

    return sorted_nodes


class RefResolver:
    def sort_schemas(
        self,
        schemas: types.ParsedSchemas,
        external_schemas: types.ResolvedSchemas = types.ResolvedSchemas(
            schemas={},
        ),
    ) -> types.ResolvedSchemas:
        """
        Sorts already parsed schemas. It is required for e.g. C++ translator.
        """
        edges = collections.defaultdict(list)
        nodes = set()
        name = ''

        def visitor(
            local_schema: types.Schema,
            parent: types.Schema | None,
        ) -> None:
            if not isinstance(local_schema, types.Ref):
                return

            cur_node: types.Schema = local_schema
            seen = set()
            indirect = False
            is_external = False
            while isinstance(cur_node, types.Ref):
                if cur_node.indirect:
                    indirect = True

                if cur_node.ref not in schemas.schemas:
                    ref = external_schemas.schemas.get(cur_node.ref)
                    if ref:
                        cur_node = ref
                        is_external = True
                    else:
                        known = '\n'.join([f'- {v}' for v in schemas.schemas.keys()])
                        if external_schemas.schemas:
                            known += '\n' + '\n'.join([f'- {v}' for v in external_schemas.schemas.keys()])
                        raise Exception(
                            f'$ref to unknown type "{cur_node.ref}", known refs:\n{known}',
                        )
                else:
                    cur_node = schemas.schemas[cur_node.ref]
                if cur_node in seen:
                    # cycle is detected
                    # an exception will be raised later in sort_dfs()
                    break
                seen.add(cur_node)
            local_schema.schema_ = cur_node
            if indirect:
                local_schema.indirect = indirect

            if isinstance(parent, types.Array):
                if name == local_schema.ref:
                    if indirect:
                        raise error.BaseError(
                            full_filepath=local_schema.source_location().filepath,
                            infile_path=local_schema.source_location().location,
                            schema_type='jsonschema',
                            msg='Extra "x-usrv-cpp-indirect" for array\'s items, it is redundant.',
                        )

                    # self-referencing through array is explicitly allowed
                    # in C++ it is not aggregation, but std::vector<T>
                    local_schema.self_ref = True
                    return

            indirect = local_schema.x_properties.get(
                'x-usrv-cpp-indirect',
                local_schema.x_properties.get('x-taxi-cpp-indirect', False),
            )
            if not indirect:
                if not is_external:
                    edges[name].append(local_schema.ref)
            else:
                # skip indirect link
                pass

        # TODO: forbid non-schemas/ $refs
        for name, schema_item in schemas.schemas.items():
            visitor(schema_item, None)
            schema_item.visit_children(visitor)
            nodes.add(name)

        sorted_nodes = sort_dfs(nodes, edges)

        sorted_schemas = types.ResolvedSchemas(schemas={})
        for node in sorted_nodes:
            sorted_schemas.schemas[node] = schemas.schemas[node]
        return sorted_schemas

    @classmethod
    def _search_refs(cls, data: Any, *, inside_items: bool):
        if isinstance(data, list):
            for item in data:
                yield from cls._search_refs(item, inside_items=False)
        elif isinstance(data, dict):
            ref = data.get('$ref')
            if (
                ref is not None
                and 'x-usrv-cpp-indirect' not in data
                and 'x-taxi-cpp-indirect' not in data
                and not inside_items
            ):
                yield ref
            for key, value in iter_schema_items(data):
                yield from cls._search_refs(
                    value,
                    inside_items=(key == 'items'),
                )

    def sort_json_types(
        self,
        types: dict[str, Any],
        erase_path_prefix: str = '',
    ) -> dict[str, Any]:
        """
        Sorts not-yet-parsed schemas. Required for correct allOf/oneOf parsing.
        """
        nodes = []
        edges = collections.defaultdict(list)

        for name, value in types.items():
            nodes.append(name.rstrip('/'))

            refs = self._search_refs(value, inside_items=False)
            for ref in refs:
                if ref.startswith('#/'):
                    edges[name.rstrip('/')].append(erase_path_prefix + ref[1:])

        sorted_nodes = sort_dfs(set(nodes), edges)

        result = dict()
        for key in sorted_nodes:
            value = types.get(key + '/')
            if value is None:
                raise Exception(
                    f'$ref to unknown type "{key}", known refs:\n{sorted_nodes}',
                )
            result[key + '/'] = value

        return result
