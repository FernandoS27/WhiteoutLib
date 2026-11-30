# SPDX-License-Identifier: BSD-3-Clause
"""Bound or skipped, and why.

An emitter that leaves a member out calls `skip()` with the reason. The
skips are recorded on the module (`BindModule.skipped`); `codegen all`
fails on any that is not listed in `tools/codegen/coverage.allow`, one per
line:

    <backend> <module> <Class.member> -- <reason>

so a member never drops out of a binding without a written reason, and it
writes `bindings/COVERAGE.md` from them. A skip that a backend inherits from
the C ABI (Java, C#, Rust call through it) is recorded once, at `c`; the
parser's drops are recorded as backend `parser`. Members marked
`@bind skip` carry their reason in the header and are not counted.
"""

from __future__ import annotations

from functools import lru_cache
from pathlib import Path

ALLOW = Path(__file__).with_name('coverage.allow')
ABI_BACKENDS = ('c', 'java', 'csharp', 'rust')   # they inherit the C ABI's skips


class Unsupported(Exception):
    """An emitter met a shape it cannot write and cannot skip either."""


@lru_cache(maxsize=None)
def allowed() -> dict[tuple[str, str, str], str]:
    out: dict[tuple[str, str, str], str] = {}
    if not ALLOW.is_file():
        return out
    for n, line in enumerate(ALLOW.read_text(encoding='utf-8').splitlines(), 1):
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        head, sep, reason = line.partition(' -- ')
        # The member may hold a space: `Track<unsigned short>.values`.
        parts = head.split(maxsplit=2)
        if not sep or len(parts) != 3 or not reason.strip():
            raise ValueError(f'{ALLOW.name}:{n}: expected '
                             f'"<backend> <module> <Class.member> -- <reason>"')
        out[(parts[0], parts[1], parts[2])] = reason.strip()
    return out


def skip(module, backend: str, kind: str, member: str, why: str) -> None:
    """Record that `backend` leaves `member` (a 'field' or 'method') out."""
    entry = (backend, kind, member, why)
    if not any(s[0] == backend and s[2] == member for s in module.skipped):
        module.skipped.append(entry)


def unaccepted(module_name: str, skipped) -> list[str]:
    """The skips of one module that coverage.allow does not list."""
    allow = allowed()
    return [f'{backend} {module_name} {member} -- {why}'
            for backend, _kind, member, why in skipped
            if (backend, module_name, member) not in allow]


def stale(skipped_by_module: dict) -> list[tuple[str, str, str]]:
    """coverage.allow lines that no skip of a full run matches any more."""
    recorded = {(backend, mod, member)
                for mod, skips in skipped_by_module.items()
                for backend, _kind, member, _why in skips}
    return sorted(k for k in allowed() if k not in recorded)
