#!/usr/bin/env python3
"""Replace `href="@ref <page>"` in generated HTML with relative page paths.

Doxygen does not resolve references inside raw HTML, and with CREATE_SUBDIRS
the generated pages live in hashed directories. Raw HTML in the docs sources
uses `href="@ref <page>"`, and this script resolves it after the Doxygen run.
"""

import collections
import os
import re
import sys

REF_RE = re.compile(r'href="@ref ([^"]+)"')


def main():
    html_dir = sys.argv[1]

    files = collections.defaultdict(list)
    for root, _, names in os.walk(html_dir):
        for name in names:
            files[name].append(os.path.join(root, name))

    errors = []
    for path in [p for paths in files.values() for p in paths if p.endswith('.html')]:
        with open(path, encoding='utf-8') as f:
            text = f.read()
        if 'href="@ref ' not in text:
            continue

        def resolve(match):
            targets = files.get(match.group(1) + '.html', [])
            if len(targets) != 1:
                errors.append(f'{path}: expected one page for "@ref {match.group(1)}", found {len(targets)}')
                return match.group(0)
            return 'href="{}"'.format(os.path.relpath(targets[0], os.path.dirname(path)))

        resolved = REF_RE.sub(resolve, text)
        with open(path, 'w', encoding='utf-8') as f:
            f.write(resolved)

    if errors:
        print('\n'.join(errors), file=sys.stderr)
        sys.exit(1)


if __name__ == '__main__':
    main()
