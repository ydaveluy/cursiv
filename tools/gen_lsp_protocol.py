#!/usr/bin/env python3
"""Write src/lsp/cursiv/protocol/Types.hpp and Messages.hpp, the types of the
Language Server Protocol, then its messages and how its types go to JSON, from
the meta model published with the specification. Run it for a new version of
the protocol; clang-format lays out what it writes."""
import json, os, subprocess, urllib.request

# The one revision of the specification both files come from: a new version is
# a change of these two lines.
VERSION = '3.18.0'
REVISION = '7051440a49b7a55df6ecba6bb3110426b4ac8abf'
URL = ('https://raw.githubusercontent.com/microsoft/language-server-protocol/'
       f'{REVISION}/_specifications/lsp/{VERSION.rpartition(".")[0]}'
       '/metaModel/metaModel.json')
model = json.load(urllib.request.urlopen(URL))
assert model['metaData']['version'] == VERSION, model['metaData']

NOTICE = f'''\
// {{}} of the Language Server Protocol {VERSION}, written by
// tools/gen_lsp_protocol.py from the specification's meta model: never edited.
//
// The comments are the specification's, Copyright (c) Microsoft Corporation,
// under CC BY 4.0: https://creativecommons.org/licenses/by/4.0/
#pragma once
'''

BASE = {'boolean': 'bool', 'integer': 'std::int32_t',
        'uinteger': 'std::uint32_t', 'decimal': 'double',
        'null': 'std::nullptr_t', 'string': 'std::string',
        'URI': 'std::string', 'DocumentUri': 'std::string',
        'RegExp': 'std::string'}
JSON = {'LSPAny': 'JsonValue', 'LSPObject': 'JsonValue::Object',
        'LSPArray': 'JsonValue::Array'}
# What the core declares: only the properties of these structures are written.
CORE = ['DiagnosticSeverity', 'DiagnosticTag', 'Position', 'Range',
        'TextDocumentContentChangeEvent', 'TextEdit', 'WorkspaceFolder']
# Never written: `cursiv::ErrorCodes` and `cursiv::TextDocumentContentChangeEvent`
# stand for them.
REPLACED = ['ErrorCodes', 'LSPErrorCodes', 'TextDocumentContentChangePartial',
            'TextDocumentContentChangeWholeDocument']

named = {t['name']: t for kind in ('structures', 'enumerations', 'typeAliases')
         for t in model[kind]}

def cpp_name(name):
    return name[0].upper() + name[1:]

def comment(item):
    text = item.get('documentation', '')
    return [f'// {line}'.rstrip() for line in text.splitlines()]

# A closed set of numbers is an enumeration; any other is named constants of
# the type its values have.
def is_enum(type):
    return (type['type']['name'] != 'string'
            and not type.get('supportsCustomValues'))

# Every structure `name` takes its properties from.
def bases(name):
    for base in named.get(name, {}).get('extends', []):
        yield base['name']
        yield from bases(base['name'])

# The alternatives of a union but null. JSON is read as the first one that
# accepts it: a structure goes before those it extends.
def alternatives(union):
    out = []
    for item in union['items']:
        if not is_null(item):
            extended = [*bases(item.get('name'))]
            at = [i for i, o in enumerate(out) if o.get('name') in extended]
            out.insert(min(at, default=len(out)), item)
    return out

def cpp_type(type):
    match type['kind']:
        case 'base':
            return BASE[type['name']]
        case 'reference':
            name = type['name']
            if name in JSON:
                return JSON[name]
            if 'values' in named[name] and not is_enum(named[name]):
                return BASE[named[name]['type']['name']]
            return cpp_name(name)
        case 'array':
            return f'std::vector<{cpp_type(type["element"])}>'
        case 'map':
            key, value = cpp_type(type['key']), cpp_type(type['value'])
            return f'std::unordered_map<{key}, {value}>'
        case 'tuple':
            return f'std::tuple<{", ".join(map(cpp_type, type["items"]))}>'
        case 'or':
            items = [cpp_type(item) for item in alternatives(type)]
            one = (items[0] if len(items) == 1
                   else f'std::variant<{", ".join(items)}>')
            return f'std::optional<{one}>' if is_nullable(type) else one
        case 'literal' if not type['value']['properties']:
            return JSON['LSPObject']
    raise ValueError(f'unknown kind of type: {type}')

def is_null(type):
    return type == {'kind': 'base', 'name': 'null'}

def is_nullable(type):
    return type['kind'] == 'or' and any(map(is_null, type['items']))

# All the properties of a structure, its own last, then those it needs first. A
# property replaces the inherited one of its name.
def properties(structure):
    found = {}
    def collect(structure):
        for base in structure.get('extends', []) + structure.get('mixins', []):
            collect(named[base['name']])
        for p in structure['properties']:
            found[p['name']] = p
    collect(structure)
    return sorted(found.values(), key=lambda p: p.get('optional', False))

def write_structure(name, structure):
    out = [*comment(structure), f'struct {name} {{']
    for p in properties(structure):
        out += comment(p)
        if p['type']['kind'] == 'stringLiteral':
            assert not p.get('optional'), p
            out.append(f'static constexpr std::string_view {p["name"]} = '
                       f'"{p["type"]["value"]}";')
            continue
        type = cpp_type(p['type'])
        if p.get('optional'):
            itself = p['type'].get('name') == structure['name']
            type = f'std::{"unique_ptr" if itself else "optional"}<{type}>'
        out.append(f'{type} {p["name"]}{{}};')
    return out + ['};', '']

def write_properties(name, structure):
    out = ['template <>', f'struct Properties<{name}> {{',
           'static void visit([[maybe_unused]] auto& visitor) {']
    for p in properties(structure):
        key, member = f'"{p["name"]}"', f'{name}::{p["name"]}'
        if p['type']['kind'] == 'stringLiteral':
            out.append(f'visitor.literal({key}, {member});')
        elif is_nullable(p['type']) and not p.get('optional'):
            out.append(f'visitor.nullable({key}, &{member});')
        else:
            out.append(f'visitor({key}, &{member});')
    return out + ['}', '};', '']

def write_enumeration(name, enumeration):
    out = comment(enumeration)
    values = enumeration['values']
    type = BASE[enumeration['type']['name']]
    if is_enum(enumeration):
        assert all(0 <= v['value'] < 256 for v in values), enumeration
        out.append(f'enum class {name} : std::uint8_t {{')
        for v in values:
            out += [*comment(v), f'{cpp_name(v["name"])} = {v["value"]},']
        return out + ['};', '']
    out.append(f'struct {name} {{')
    type = 'const char*' if type == 'std::string' else type
    for v in values:
        out += [*comment(v), f'static constexpr {type} {cpp_name(v["name"])} = '
                f'{json.dumps(v["value"])};']
    names = ', '.join(cpp_name(v['name']) for v in values)
    item = 'std::string_view' if type == 'const char*' else type
    out += ['// Each of them, in the order of the specification.',
            f'static constexpr std::array<{item}, {len(values)}> kValues{{'
            f'{names}}};']
    return out + ['};', '']

# The named types `type` holds by value or in a container.
def references(type):
    if type['kind'] == 'reference':
        yield type['name']
    for key in ('element', 'key', 'value'):
        if isinstance(type.get(key), dict) and 'kind' in type[key]:
            yield from references(type[key])
    for item in type.get('items', []):
        yield from references(item)

types = []
lists = []
written = {*JSON, *REPLACED}

# After what it refers to.
def write_type(name):
    if name in written:
        return
    written.add(name)
    type, cpp = named[name], cpp_name(name)
    if 'values' in type:
        if name not in CORE:
            types.extend(write_enumeration(cpp, type))
        return
    inner = ([p['type'] for p in properties(type)] if 'properties' in type
             else [type['type']])
    for t in inner:
        for reference in references(t):
            write_type(reference)
    if 'properties' in type:
        if name not in CORE:
            types.extend(write_structure(cpp, type))
        lists.extend(write_properties(cpp, type))
    elif name not in CORE:
        types.extend([*comment(type), f'using {cpp} = {cpp_type(type["type"])};',
                      ''])

for name in named:
    # A name with an underscore is only a base of others.
    if not name.startswith('_'):
        write_type(name)

SENDER = {'clientToServer': 'Client', 'serverToClient': 'Server',
          'both': 'Both'}

def write_message(message):
    assert ('result' in message) == message['typeName'].endswith('Request')
    out = [*comment(message), f'struct {message["typeName"]} {{',
           'static constexpr std::string_view kMethod = '
           f'"{message["method"]}";',
           'static constexpr Sender kSender = '
           f'Sender::{SENDER[message["messageDirection"]]};']
    for key in ('params', 'result', 'partialResult', 'errorData',
                'registrationOptions'):
        if key in message:
            out.append(f'using {cpp_name(key)} = {cpp_type(message[key])};')
    return out + ['};', '']

TYPES = f'''\
{NOTICE.format('The types')}
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <variant>
#include <vector>

#include "cursiv/text/Range.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/workspace/WorkspaceFolder.hpp"

namespace cursiv::lsp {{

{chr(10).join(types)}
}}  // namespace cursiv::lsp
'''
messages = [line for message in model['requests'] + model['notifications']
            for line in write_message(message)]
MESSAGES = f'''\
{NOTICE.format('The messages')}
#include <cstddef>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

#include "cursiv/protocol/Message.hpp"
#include "cursiv/protocol/Serialization.hpp"
#include "cursiv/protocol/Types.hpp"

namespace cursiv::lsp {{

{chr(10).join(messages)}
// What `Serializer` reads and writes of each structure.

template <>
struct Properties<TextDocumentContentChangeEvent> {{
static void visit(auto& visitor) {{
visitor("range", &TextDocumentContentChangeEvent::range);
visitor("text", &TextDocumentContentChangeEvent::text);
}}
}};

{chr(10).join(lists)}
}}  // namespace cursiv::lsp
'''

folder = os.path.join(os.path.dirname(__file__), '..', 'src', 'lsp', 'cursiv',
                      'protocol')
# Beside what is written by hand, or the layout has moved.
assert os.path.isfile(os.path.join(folder, 'Serialization.hpp')), folder
for name, text in (('Types.hpp', TYPES), ('Messages.hpp', MESSAGES)):
    path = os.path.join(folder, name)
    text = subprocess.run(['clang-format', f'--assume-filename={path}'],
                          input=text, capture_output=True, text=True,
                          check=True).stdout
    open(path, 'w').write(text)
    print(path, len(text.splitlines()), 'lines')
