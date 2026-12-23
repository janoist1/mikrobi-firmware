"""Keep board facts out of the code: no board name, pin number or panel size but in profiles/boards/."""

import re
import tomllib

from inventory import ROOT

COMMENT = re.compile(r'"(?:\\.|[^"\\\n])*"|//[^\n]*|/\*.*?\*/', re.DOTALL)
# Names of a pin: `lcd_pin`, `mosi_io_num`, `sda`, `pin_xclk`. The count and the mask are none.
PIN = (r"\b(?:(?:\w+_)?(?:pin|gpio|sda|scl|mosi|miso|sclk|mclk|bclk|dout|din|io_num)"
       r"(?:_(?:pin|gpio|num|io))?|pin_(?!count\b|bit_mask\b)\w+)_?")
PINS = re.compile(
    r"\b(?:GPIO_NUM|ADC_CHANNEL)_\d+"
    r"|\bpin_bit_mask\s*=[^;,}]*<<\s*\(?\s*\d+"
    r"|\bPin(?:\s+\w+)?\s*[({]\s*\d+"
    r"|\bgpio_num_t\s*>?\s*[({]\s*\d+"
    r"|\bgpio_\w+\s*\(\s*\d+"
    rf"|{PIN}\s*(?:={{1,2}}|[({{])\s*\d+"
    rf"|#[ \t]*define[ \t]+{PIN}[ \t]+\(?\d+", re.IGNORECASE)


def board_patterns(boards):
    """What the profiles make a board constant."""
    patterns = [("pin number", PINS)]
    for board in boards:
        name, display = re.escape(board["name"]), board["display"]
        sides = [str(display["native_width"]), str(display["native_height"])]
        patterns.append(("board name", re.compile(rf"(?<![a-z0-9]){name}(?![a-z0-9])", re.IGNORECASE)))
        for first, second in (sides, sides[::-1]):
            # Both sides close together, or one of them given to something named after a side.
            patterns.append(("panel size", re.compile(
                rf"\b{first}[uUlL]*\b[^\d;]{{0,40}}\b{second}[uUlL]*\b"
                rf"|(?:width|height)_?\s*(?:={{1,2}}|[({{])\s*{first}[uUlL]*\b"
                rf"|#[ \t]*define[ \t]+\w*(?:width|height)[ \t]+\(?{first}[uUlL]*\b", re.IGNORECASE)))
    return patterns


def code(text):
    """The text without comments. Strings and line numbers stay."""
    return COMMENT.sub(lambda match: match[0] if match[0][0] == '"' else "\n" * match[0].count("\n"), text)


def find(text, patterns):
    text = code(text)
    return sorted({(text.count("\n", 0, match.start()) + 1, what, match[0])
                   for what, pattern in patterns for match in pattern.finditer(text)})


def check(paths):
    boards = [tomllib.loads(path.read_text()) for path in sorted((ROOT / "profiles/boards").glob("*.toml"))]
    if not boards:
        raise ValueError("no board profile")
    patterns = board_patterns(boards)
    found = [f"{path}:{line}: {what} {text!r}" for path in paths
             for line, what, text in find((ROOT / path).read_text(), patterns)]
    if found:
        raise ValueError("board constants outside profiles/boards/\n" + "\n".join(found))
