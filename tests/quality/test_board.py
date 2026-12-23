"""The board profiles, their generator and the gate on constants outside them."""

import copy
import sys
import tempfile
import tomllib
import unittest
import unittest.mock
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools/build"), str(ROOT / "tools/gates")]

import board  # noqa: E402
import board_constants  # noqa: E402
import t25s  # noqa: E402

TABLE = (ROOT / "profiles/base/partitions.csv").read_text()


class BoardTest(unittest.TestCase):
    def setUp(self):
        self.board = board.load("t25s")

    def rejects(self, message, *changes, name="t25s"):
        """Each change is a path and a value. None removes the entry."""
        changed = copy.deepcopy(board.load(name))
        for path, value in changes:
            *parents, key = path.split(".")
            table = changed
            for parent in parents:
                table = table[parent]
            if value is None:
                del table[key]
            else:
                table[key] = value
        with self.assertRaisesRegex(ValueError, message):
            board.check(name, changed)

    def test_missing_unknown_and_duplicate_entries_fail(self):
        for path in ("version", "capabilities", "audio", "display.dc", "sdk.console", "camera.data"):
            self.rejects(f"missing.*{path.split('.')[-1]}", (path, None))
        for path, value in (("led", {"pin": 48}), ("audio.sda", 1), ("sdk.psram_mb", 8)):
            self.rejects(f"unknown.*{path.split('.')[-1]}", (path, value))
        with tempfile.TemporaryDirectory() as folder:
            text = (board.PROFILES / "t25s.toml").read_text()
            for wrong in (text + "\n[rail]\npin = 1\n", text.replace("ws = 13", "ws = 13\nws = 11")):
                (Path(folder) / "t25s.toml").write_text(wrong)
                with unittest.mock.patch.object(board, "PROFILES", Path(folder)):
                    with self.assertRaisesRegex(ValueError, "t25s.toml: .*(twice|overwrite)"):
                        board.load("t25s")

    def test_invalid_values_fail(self):
        for path, value in (("rail.pin", True), ("rail.pin", "47"), ("rail.active_low", 0),
                            ("sdk.flash_mb", 12), ("sdk.console", "uart1"), ("sdk.target", "esp32"),
                            ("audio.i2c_address", 0x80), ("audio.codec", 'x"y'), ("audio.input_slots", []),
                            ("audio.input_slots", ["speaker"]), ("camera.data", [7, 43]),
                            ("display.clock_hz", 0), ("display.clock_hz", 80_000_001),
                            ("i2c.clock_hz", 1_000_001), ("audio.sample_rate_hz", 192_001),
                            ("backlight.pwm_hz", 1_000_001), ("display.native_width", 65_536),
                            ("display.native_height", 0), ("display.format", "rgb888")):
            self.rejects(f"{path}: invalid value", (path, value))
        self.rejects("expected a table", ("rail", 47))
        self.rejects("version: expected", ("version", 2))
        self.rejects("name: differs", ("name", "other"))
        for name in ("selected", "types", "union", "int"):
            changed = {**copy.deepcopy(self.board), "name": name}
            with self.assertRaisesRegex(ValueError, "no usable name"):
                board.check(name, changed)
        self.rejects("no microphone", ("audio.input_slots", ["reference", "unused"]))

    def test_pins_that_are_taken_or_unusable_fail(self):
        self.rejects("i2c.sda: GPIO 47 belongs to rail.pin", ("i2c.sda", 47))
        self.rejects("camera.data: GPIO 14 belongs to audio.bclk", ("camera.data", [7, 43, 5, 6, 8, 44, 10, 14]))
        for pin in range(26, 38):
            self.rejects("belongs to the flash or PSRAM", ("rail.pin", pin))
        for pin in (22, 25):
            self.rejects("does not exist", ("rail.pin", pin))
        for pin in (-1, 49):
            self.rejects("invalid value", ("rail.pin", pin))
        self.rejects("battery.sense_adc: GPIO 11 is not on ADC1", ("battery.sense_adc", 11))
        # Quad PSRAM leaves the upper five pins free.
        self.rejects("belongs to the flash or PSRAM", ("rail.pin", 32), name="synthetic")
        free = board.load("synthetic")
        free["rail"]["pin"] = 33
        board.check("synthetic", free)

    def test_the_console_never_takes_a_camera_pin(self):
        self.rejects("camera.data: GPIO 43 belongs to the console", ("sdk.console", "uart0"))
        self.rejects("rail.pin: GPIO 19 belongs to the console", ("rail.pin", 19))
        defaults = board.sdk_defaults(self.board)
        for line in ("CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y", "CONFIG_ESP_CONSOLE_SECONDARY_NONE=y"):
            self.assertIn(line, defaults.splitlines())
            # What the SDK does with a profile that names another console: the board's line is lost.
            with self.assertRaisesRegex(ValueError, line):
                t25s.check_config(defaults, defaults.replace(line, "CONFIG_OTHER=y"))

    def test_a_shared_bus_is_declared(self):
        self.rejects("i2c.users: the devices", ("i2c.users", ["audio"]))
        self.rejects("i2c.users: the devices", ("i2c.users", ["audio", "audio", "camera"]))
        self.rejects("used twice on one bus", ("camera.i2c_address", 0x10))
        self.rejects("i2c.users: the devices", ("i2c.users", ["audio", "camera"]), name="synthetic")

    def test_capabilities_and_sections_agree(self):
        self.rejects("unknown.*camera", ("capabilities", ["ble"]))
        self.rejects("missing.*camera", ("capabilities", ["camera", "volume"]), name="synthetic")
        self.rejects("unknown.*volume", ("volume", {"adc": 9}))
        self.rejects("missing.*volume", ("capabilities", ["ble", "camera", "volume"]))
        self.assertIn("inline constexpr bool has_volume = false;", board.header(self.board))
        self.assertIn("inline constexpr bool has_volume = true;", board.header(board.load("synthetic")))
        self.rejects("listed twice", ("capabilities", ["camera", "camera"]))
        self.rejects("expected a list", ("capabilities", ["wifi"]))

    def test_flash_partitions_and_sdk_options_follow_the_profile(self):
        board.check_partitions(self.board, TABLE)
        with self.assertRaisesRegex(ValueError, "beyond the flash"):
            board.check_partitions(board.load("synthetic"), TABLE)
        with self.assertRaisesRegex(ValueError, "ota_1: overlaps"):
            board.check_partitions(self.board, TABLE.replace("0x420000", "0x410000"))
        with self.assertRaisesRegex(ValueError, "nvs: overlaps"):
            board.check_partitions(self.board, TABLE.replace("0x9000", "0x8000"))
        # The profile alone gives these options.
        owned = {line.split("=")[0] for name in ("t25s", "synthetic")
                 for line in board.sdk_defaults(board.load(name)).splitlines()}
        self.assertTrue({"CONFIG_ESPTOOLPY_FLASHSIZE_16MB", "CONFIG_SPIRAM_MODE_OCT"} <= owned)
        for path in (ROOT / "profiles/base").glob("*.defaults"):
            self.assertFalse(owned & {line.split("=")[0] for line in path.read_text().splitlines()})
        self.assertEqual(t25s.BOARD, "t25s")

    def test_the_header_is_deterministic_and_plain(self):
        reordered = dict(reversed([(key, dict(reversed(value.items())) if type(value) is dict else value)
                                   for key, value in self.board.items()]))
        text = board.header(self.board)
        self.assertEqual(board.header(board.check("t25s", reordered)), text)
        self.assertIn("inline constexpr Pin sclk{46};", text)
        self.assertIn("inline constexpr std::uint16_t width = 296;", text)
        self.assertIn("inline constexpr bool has_camera = false;", board.header(board.load("synthetic")))
        with tempfile.TemporaryDirectory() as folder:
            board.write(folder, "t25s")
            files = sorted((Path(folder) / "mikrobi/board").iterdir())
            self.assertEqual([path.name for path in files], ["selected.hpp", "t25s.hpp", "types.hpp"])
            includes = {line for path in files for line in path.read_text().splitlines()
                        if line.startswith("#include <")}
        self.assertEqual(includes, {"#include <array>", "#include <cstdint>", "#include <string_view>"})

    def test_constants_outside_the_profiles_are_found(self):
        patterns = board_constants.board_patterns(
            [tomllib.loads(path.read_text()) for path in board.PROFILES.glob("*.toml")])
        for seeded in ("auto pin = GPIO_NUM_42;", "gpio_set_level(47, 1);", "bus.mosi_io_num = 39;",
                       "constexpr Pin backlight{42};", "static_cast<gpio_num_t>(47)", "int sda{1};",
                       "constexpr int lcd_width = 296;", "Geometry size{296, 240};",
                       "Size s{240U, 296U};", "int width = 296;\nint height = 240;",
                       'log("T25S");', "#define LCD_PIN 42", "#define BACKLIGHT_GPIO 42",
                       "#define LCD_WIDTH 296", ".pin_bit_mask = 1ULL << 47,", ".pin_xclk = 17,",
                       ".pin_d0 = 7,", "auto c = ADC_CHANNEL_8;", '#include "mikrobi/board/t25s.hpp"'):
            self.assertTrue(board_constants.find(seeded, patterns), seeded)
        for fine in ("// 296 x 240 on the T25S", "/* GPIO_NUM_42 */ int x;", "std::array<int, 240> tick;",
                     "x.mosi_io_num = -1;", "board::selected::rail::pin", "b < 224 ? 1 : b < 240 ? 2 : 3",
                     "int spin = 3;", "int pin_count = 3;", ".pin_bit_mask = 1ULL << number,",
                     "#define LCD_PIN board::selected::backlight::pin", "#define SCREEN_WIDTH width", "auto w = selected::display::width;"):
            self.assertFalse(board_constants.find(fine, patterns), fine)
        self.assertEqual(board_constants.find("/* a\nb */\nint pin = 4;", patterns)[0][0], 3)


if __name__ == "__main__":
    unittest.main()
