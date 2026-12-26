"""Canonical motor calibration configuration parser, validator, and atomic writer."""

from dataclasses import dataclass
from pathlib import Path
import argparse
import os
import re
import struct
import sys
import tempfile
import threading

MIN_GAIN_PERCENT = 50
MAX_GAIN_PERCENT = 100
SCHEMA_VERSION = 1
CANONICAL_REL_PATH = Path("firmware/ESP32_BLE_Car/motor_calibration.h")

_WRITE_LOCK = threading.Lock()


class CalibrationError(RuntimeError):
    """Raised when motor calibration configuration is missing, malformed, or out of range."""


def _validate_gain(value, index):
    if isinstance(value, bool) or not isinstance(value, int):
        raise CalibrationError(f"M{index + 1} gain must be an integer")
    if not (MIN_GAIN_PERCENT <= value <= MAX_GAIN_PERCENT):
        raise CalibrationError(
            f"M{index + 1} gain {value} out of range [{MIN_GAIN_PERCENT}, {MAX_GAIN_PERCENT}]"
        )


def _validate_sign(value, index):
    if isinstance(value, bool) or not isinstance(value, int) or value not in (-1, 1):
        raise CalibrationError(f"M{index + 1} sign must be +1 or -1")


@dataclass(frozen=True)
class MotorCalibrationProfile:
    gains: tuple[int, int, int, int] = (100, 100, 100, 100)
    signs: tuple[int, int, int, int] = (1, 1, 1, 1)
    revision: int = 1
    schema_version: int = SCHEMA_VERSION

    def __post_init__(self):
        gains = tuple(self.gains)
        signs = tuple(self.signs)
        if len(gains) != 4:
            raise CalibrationError("gains must have exactly 4 entries")
        if len(signs) != 4:
            raise CalibrationError("signs must have exactly 4 entries")
        for idx, gain in enumerate(gains):
            _validate_gain(gain, idx)
        for idx, sign in enumerate(signs):
            _validate_sign(sign, idx)
        if isinstance(self.revision, bool) or not isinstance(self.revision, int) or self.revision < 1:
            raise CalibrationError("revision must be an integer >= 1")
        if self.schema_version != SCHEMA_VERSION:
            raise CalibrationError(f"unsupported schema_version {self.schema_version}")
        object.__setattr__(self, "gains", gains)
        object.__setattr__(self, "signs", signs)

    def crc16(self) -> int:
        return profile_crc16(self.gains, self.signs, self.revision, self.schema_version)

    def with_gains(self, gains, revision=None) -> "MotorCalibrationProfile":
        next_rev = self.revision + 1 if revision is None else revision
        return MotorCalibrationProfile(
            gains=tuple(gains),
            signs=self.signs,
            revision=next_rev,
            schema_version=self.schema_version,
        )


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def profile_crc16(gains, signs=(1, 1, 1, 1), revision=1, schema_version=SCHEMA_VERSION) -> int:
    if len(gains) != 4 or len(signs) != 4:
        raise CalibrationError("gains and signs must have length 4")
    sign_bits = 0
    for idx, sign in enumerate(signs):
        _validate_sign(sign, idx)
        if sign == 1:
            sign_bits |= 1 << idx
    payload = struct.pack(
        "<BBBBBB I",
        schema_version & 0xFF,
        int(gains[0]) & 0xFF,
        int(gains[1]) & 0xFF,
        int(gains[2]) & 0xFF,
        int(gains[3]) & 0xFF,
        sign_bits & 0xFF,
        int(revision) & 0xFFFFFFFF,
    )
    return crc16_ccitt(payload)


_DEFINE_RE = re.compile(r"^\s*#\s*define\s+([A-Z0-9_]+)\s+([+-]?\d+)u?\s*$")


def parse_header(text: str) -> MotorCalibrationProfile:
    if not isinstance(text, str) or not text.strip():
        raise CalibrationError("calibration header is empty")
    values = {}
    for line in text.splitlines():
        match = _DEFINE_RE.match(line)
        if match:
            name, raw_val = match.group(1), match.group(2)
            values[name] = int(raw_val, 10)

    required = (
        "IT4062_MOTOR_CALIBRATION_SCHEMA_VERSION",
        "IT4062_MOTOR_CALIBRATION_REVISION",
        "IT4062_M1_GAIN_PERCENT",
        "IT4062_M2_GAIN_PERCENT",
        "IT4062_M3_GAIN_PERCENT",
        "IT4062_M4_GAIN_PERCENT",
        "IT4062_DIR_M1",
        "IT4062_DIR_M2",
        "IT4062_DIR_M3",
        "IT4062_DIR_M4",
    )
    missing = [key for key in required if key not in values]
    if missing:
        raise CalibrationError("missing calibration macros: " + ", ".join(missing))

    return MotorCalibrationProfile(
        gains=(
            values["IT4062_M1_GAIN_PERCENT"],
            values["IT4062_M2_GAIN_PERCENT"],
            values["IT4062_M3_GAIN_PERCENT"],
            values["IT4062_M4_GAIN_PERCENT"],
        ),
        signs=(
            values["IT4062_DIR_M1"],
            values["IT4062_DIR_M2"],
            values["IT4062_DIR_M3"],
            values["IT4062_DIR_M4"],
        ),
        revision=values["IT4062_MOTOR_CALIBRATION_REVISION"],
        schema_version=values["IT4062_MOTOR_CALIBRATION_SCHEMA_VERSION"],
    )


def render_header(profile: MotorCalibrationProfile) -> str:
    if not isinstance(profile, MotorCalibrationProfile):
        raise CalibrationError("expected MotorCalibrationProfile")

    def fmt_sign(sign: int) -> str:
        return "+1" if sign == 1 else "-1"

    lines = [
        "#pragma once",
        "",
        "// Canonical IT4062 persistent motor calibration configuration.",
        "// Directly included by firmware/ESP32_BLE_Car/ESP32_BLE_Car.ino and validated",
        "// at compile time. Neutral 100% defaults are initial values, not measured data.",
        "",
        f"#define IT4062_MOTOR_CALIBRATION_SCHEMA_VERSION {profile.schema_version}",
        f"#define IT4062_MOTOR_CALIBRATION_REVISION {profile.revision}u",
        f"#define IT4062_MOTOR_GAIN_MIN_PERCENT {MIN_GAIN_PERCENT}",
        f"#define IT4062_MOTOR_GAIN_MAX_PERCENT {MAX_GAIN_PERCENT}",
        "",
        "#ifndef IT4062_M1_GAIN_PERCENT",
        f"#define IT4062_M1_GAIN_PERCENT {profile.gains[0]}",
        "#endif",
        "#ifndef IT4062_M2_GAIN_PERCENT",
        f"#define IT4062_M2_GAIN_PERCENT {profile.gains[1]}",
        "#endif",
        "#ifndef IT4062_M3_GAIN_PERCENT",
        f"#define IT4062_M3_GAIN_PERCENT {profile.gains[2]}",
        "#endif",
        "#ifndef IT4062_M4_GAIN_PERCENT",
        f"#define IT4062_M4_GAIN_PERCENT {profile.gains[3]}",
        "#endif",
        "",
        "#ifndef IT4062_DIR_M1",
        f"#define IT4062_DIR_M1 {fmt_sign(profile.signs[0])}",
        "#endif",
        "#ifndef IT4062_DIR_M2",
        f"#define IT4062_DIR_M2 {fmt_sign(profile.signs[1])}",
        "#endif",
        "#ifndef IT4062_DIR_M3",
        f"#define IT4062_DIR_M3 {fmt_sign(profile.signs[2])}",
        "#endif",
        "#ifndef IT4062_DIR_M4",
        f"#define IT4062_DIR_M4 {fmt_sign(profile.signs[3])}",
        "#endif",
        "",
        "static_assert(IT4062_MOTOR_CALIBRATION_SCHEMA_VERSION == 1,",
        '              "Unsupported motor calibration schema version");',
        "static_assert(IT4062_MOTOR_CALIBRATION_REVISION >= 1u,",
        '              "Motor calibration revision must be >= 1");',
        "static_assert(IT4062_M1_GAIN_PERCENT >= IT4062_MOTOR_GAIN_MIN_PERCENT &&",
        "              IT4062_M1_GAIN_PERCENT <= IT4062_MOTOR_GAIN_MAX_PERCENT &&",
        "              IT4062_M2_GAIN_PERCENT >= IT4062_MOTOR_GAIN_MIN_PERCENT &&",
        "              IT4062_M2_GAIN_PERCENT <= IT4062_MOTOR_GAIN_MAX_PERCENT &&",
        "              IT4062_M3_GAIN_PERCENT >= IT4062_MOTOR_GAIN_MIN_PERCENT &&",
        "              IT4062_M3_GAIN_PERCENT <= IT4062_MOTOR_GAIN_MAX_PERCENT &&",
        "              IT4062_M4_GAIN_PERCENT >= IT4062_MOTOR_GAIN_MIN_PERCENT &&",
        "              IT4062_M4_GAIN_PERCENT <= IT4062_MOTOR_GAIN_MAX_PERCENT,",
        '              "Motor calibration gains must be in [50, 100] percent");',
        "static_assert((IT4062_DIR_M1 == 1 || IT4062_DIR_M1 == -1) &&",
        "              (IT4062_DIR_M2 == 1 || IT4062_DIR_M2 == -1) &&",
        "              (IT4062_DIR_M3 == 1 || IT4062_DIR_M3 == -1) &&",
        "              (IT4062_DIR_M4 == 1 || IT4062_DIR_M4 == -1),",
        '              "Motor direction signs must be +1 or -1");',
        "",
    ]
    return "\n".join(lines)


def load_calibration(path: Path) -> MotorCalibrationProfile:
    target = Path(path)
    if not target.is_file():
        raise CalibrationError(f"calibration file not found: {target}")
    try:
        text = target.read_text(encoding="utf-8")
    except OSError as exc:
        raise CalibrationError(f"failed to read calibration file {target}: {exc}") from exc
    return parse_header(text)


def save_calibration_atomic(path: Path, profile: MotorCalibrationProfile) -> None:
    target = Path(path)
    rendered = render_header(profile)
    # Re-parse rendered content before touching disk so invalid serialization can never persist.
    parse_header(rendered)

    with _WRITE_LOCK:
        target.parent.mkdir(parents=True, exist_ok=True)
        fd, tmp_name = tempfile.mkstemp(
            prefix=".motor_calibration.",
            suffix=".tmp",
            dir=str(target.parent),
        )
        tmp_path = Path(tmp_name)
        try:
            with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as handle:
                handle.write(rendered)
                handle.flush()
                os.fsync(handle.fileno())
            os.replace(tmp_path, target)
        except Exception as exc:
            try:
                tmp_path.unlink(missing_ok=True)
            except OSError:
                pass
            raise CalibrationError(f"atomic calibration save failed for {target}: {exc}") from exc


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", type=Path, required=True, help="validate motor_calibration.h")
    args = parser.parse_args(argv)
    try:
        profile = load_calibration(args.check)
    except CalibrationError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    print(
        f"OK rev={profile.revision} gains={list(profile.gains)} "
        f"signs={list(profile.signs)} crc=0x{profile.crc16():04x}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
