"""How a game compiles a source file it shares with other games (unification, 2026-12-10).

Shared files (links to shared/) keep each game's own lines behind #if defined(GAME_<X>). A test that compiles such a
file passes the game's macros, as its Makefile does (game_define); a test that reads one reads the game's view of it
(game_view): the file with its own macro defined and every other game's identity macro undefined, resolved by unifdef.
"""
import functools
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
GAMES = ROOT / 'games'
FAMILY = {'GAME_BOTW', 'GAME_TOTK', 'GAME_NS2'}   # games/totk's builds set these themselves


@functools.lru_cache(maxsize=None)
def game_define(game):
    """The -D flags of games/<game>/Makefile's GAME_DEFINE (tests/test_game_define.py), [] without one."""
    mk = GAMES / game / 'Makefile'
    m = re.search(r'^GAME_DEFINE := ([^#\n]*)', mk.read_text(), re.M) if mk.is_file() else None
    return m.group(1).split() if m else []


@functools.lru_cache(maxsize=None)
def identity_macros():
    """Every game's identity macro: the one GAME_<X> its game_version.h defines that is not games/totk's family."""
    found = set()
    for gv in GAMES.glob('*/runtime/game_version.h'):
        own = set(re.findall(r'^#define (GAME_[A-Z0-9_]+) 1\b', gv.read_text(), re.M)) - FAMILY
        if len(own) == 1:
            found |= own
    return frozenset(found)


def game_view(game, path):
    """The text of path as games/<game> compiles it."""
    own = [f[2:].split('=')[0] for f in game_define(game) if f.startswith('-D')]
    others = sorted(identity_macros() - set(own))
    args = ['unifdef'] + [f'-D{m}=1' for m in own] + [f'-U{m}' for m in others] + [str(path)]
    r = subprocess.run(args, capture_output=True, text=True)
    if r.returncode not in (0, 1):
        raise RuntimeError(f'unifdef {path}: {r.stderr.strip()}')
    return r.stdout
