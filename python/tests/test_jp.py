"""The Japanese (1.0) game: detected from its ROM, with its own build.

Needs ``baserom.jp.z64`` at the repo root (or ``SM64_BINDS_ROM_JP``); the US
comparisons need the US ROM too. Each test skips without what it needs.
"""

import os

import pytest

from conftest import ROM_PATH, input_script

_REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
JP_ROM_PATH = os.environ.get("SM64_BINDS_ROM_JP", os.path.join(_REPO_ROOT, "baserom.jp.z64"))


@pytest.fixture(scope="module")
def jp():
    from sm64_binds import SM64GameGenerator

    if not os.path.exists(JP_ROM_PATH):
        pytest.skip(f"no JP .z64 ROM at {JP_ROM_PATH}")
    return SM64GameGenerator.from_file(JP_ROM_PATH)


def _play(game, script):
    from sm64_binds import GamePad

    for button, x, y in script:
        game.step_game(GamePad(button, x, y))


def test_the_rom_is_detected(jp):
    from sm64_binds import detect_rom_version

    with open(JP_ROM_PATH, "rb") as f:
        assert detect_rom_version(f.read()) == "jp"
    assert detect_rom_version(b"not a rom") is None
    assert jp.get_version() == "jp"
    assert jp.create_game().get_version() == "jp"


def test_the_us_rom_is_still_us():
    from sm64_binds import SM64GameGenerator

    if not os.path.exists(ROM_PATH):
        pytest.skip(f"no US .z64 ROM at {ROM_PATH}")
    generator = SM64GameGenerator.from_file(ROM_PATH)
    assert generator.get_version() == "us"
    assert generator.create_game().get_version() == "us"


def test_an_unknown_rom_names_both_hashes():
    from sm64_binds import ROM_HASHES, SM64GameGenerator

    with pytest.raises(ValueError) as e:
        SM64GameGenerator.new(b"not a rom")
    assert ROM_HASHES["us"] in str(e.value) and ROM_HASHES["jp"] in str(e.value)


def test_the_jp_game_plays_and_copies_stay_in_lockstep(jp):
    game = jp.create_game()
    fresh = game.get_game_state()
    script = input_script(1600)
    _play(game, script[:1200])
    assert game.get_game_state() != fresh
    clone = jp.copy(game)
    _play(game, script[1200:])
    _play(clone, script[1200:])
    assert clone.get_game_state() == game.get_game_state()


def test_the_same_inputs_give_another_game_than_us(jp):
    from sm64_binds import SM64GameGenerator

    if not os.path.exists(ROM_PATH):
        pytest.skip(f"no US .z64 ROM at {ROM_PATH}")
    us = SM64GameGenerator.from_file(ROM_PATH).create_game()
    game = jp.create_game()
    script = input_script(1500)
    _play(us, script)
    _play(game, script)
    # By now the two releases are in different places of their menus and intro.
    assert us.get_game_state() != game.get_game_state()
