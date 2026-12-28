#!/usr/bin/env python3
"""Generate the pump's list of time zones from the IANA time zone database.

The database is the source of truth. This script takes the current rule of every
place in PLACES, checks it against the database for FIRST_YEAR..LAST_YEAR and
refuses to write anything that does not match exactly.

Usage:
    pip install tzdata==2026.6
    python3 scripts/generate_time_zones.py          # write the generated files
    python3 scripts/generate_time_zones.py --check  # fail if they are out of date
"""

from __future__ import annotations

import argparse
import calendar
import importlib.metadata
import importlib.resources
import re
import sys
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import NamedTuple, Optional
from zoneinfo import ZoneInfo

TZDATA_VERSION = "2026.6"  # PyPI package version, IANA release 2026f
CHECK_START = datetime(2026, 12, 1, tzinfo=timezone.utc)
LAST_YEAR = 2099

ROOT = Path(__file__).resolve().parent.parent
TABLE_FILE = ROOT / "lib/utils/TimeZonePlaces.cpp"
TEST_FILE = ROOT / "tests/lib/utils/local_time/TimeZoneChanges.h"

# (region, label on the pump, IANA name, other IANA names that must behave the same)
PLACES = [
    ("EUROPE", "Azores", "Atlantic/Azores", []),
    ("EUROPE", "London, Dublin", "Europe/London", ["Europe/Dublin"]),
    ("EUROPE", "Lisbon, Canary Is.", "Europe/Lisbon", ["Atlantic/Canary", "Atlantic/Madeira", "Atlantic/Faroe"]),
    ("EUROPE", "Reykjavik", "Atlantic/Reykjavik", []),
    ("EUROPE", "Amsterdam, Brussels", "Europe/Amsterdam", ["Europe/Brussels", "Europe/Luxembourg"]),
    ("EUROPE", "Berlin, Vienna, Zurich", "Europe/Berlin", ["Europe/Vienna", "Europe/Zurich"]),
    ("EUROPE", "Paris, Madrid, Rome", "Europe/Paris", ["Europe/Madrid", "Europe/Rome", "Europe/Malta"]),
    ("EUROPE", "Copenhagen, Oslo", "Europe/Copenhagen", ["Europe/Oslo", "Europe/Stockholm"]),
    ("EUROPE", "Warsaw, Prague", "Europe/Warsaw", ["Europe/Prague", "Europe/Budapest", "Europe/Bratislava"]),
    ("EUROPE", "Belgrade, Zagreb", "Europe/Belgrade", ["Europe/Zagreb", "Europe/Ljubljana", "Europe/Sarajevo"]),
    ("EUROPE", "Athens, Bucharest", "Europe/Athens", ["Europe/Bucharest", "Europe/Sofia", "Asia/Nicosia"]),
    ("EUROPE", "Helsinki, Kyiv, Riga", "Europe/Helsinki",
     ["Europe/Kyiv", "Europe/Riga", "Europe/Tallinn", "Europe/Vilnius"]),
    ("EUROPE", "Kaliningrad", "Europe/Kaliningrad", []),
    ("EUROPE", "Istanbul", "Europe/Istanbul", []),
    ("EUROPE", "Moscow, Minsk", "Europe/Moscow", ["Europe/Minsk"]),
    ("EUROPE", "Samara", "Europe/Samara", []),
    ("NORTH_AMERICA", "Honolulu", "Pacific/Honolulu", []),
    ("NORTH_AMERICA", "Anchorage", "America/Anchorage", []),
    ("NORTH_AMERICA", "Los Angeles, Seattle", "America/Los_Angeles", []),
    ("NORTH_AMERICA", "Vancouver, Phoenix", "America/Vancouver", ["America/Phoenix"]),
    ("NORTH_AMERICA", "Denver", "America/Denver", []),
    ("NORTH_AMERICA", "Edmonton, Regina", "America/Edmonton", ["America/Regina"]),
    ("NORTH_AMERICA", "Mexico City", "America/Mexico_City", ["America/Guatemala", "America/Costa_Rica"]),
    ("NORTH_AMERICA", "Chicago, Dallas", "America/Chicago", []),
    ("NORTH_AMERICA", "Winnipeg, Panama", "America/Winnipeg", ["America/Panama", "America/Jamaica"]),
    ("NORTH_AMERICA", "New York, Toronto", "America/New_York", ["America/Toronto"]),
    ("NORTH_AMERICA", "Puerto Rico", "America/Puerto_Rico", ["America/Curacao", "America/Aruba"]),
    ("NORTH_AMERICA", "Halifax", "America/Halifax", []),
    ("NORTH_AMERICA", "St. John's", "America/St_Johns", []),
    ("SOUTH_AMERICA", "Bogota, Lima, Quito", "America/Bogota", ["America/Lima", "America/Guayaquil"]),
    ("SOUTH_AMERICA", "Caracas, La Paz", "America/Caracas", ["America/La_Paz"]),
    ("SOUTH_AMERICA", "Santiago", "America/Santiago", []),
    ("SOUTH_AMERICA", "Asuncion", "America/Asuncion", []),
    ("SOUTH_AMERICA", "Sao Paulo", "America/Sao_Paulo", []),
    ("SOUTH_AMERICA", "Buenos Aires", "America/Argentina/Buenos_Aires", ["America/Montevideo"]),
    ("SOUTH_AMERICA", "Paramaribo", "America/Paramaribo", []),
    ("AFRICA", "Accra, Dakar", "Africa/Accra", ["Africa/Dakar", "Africa/Abidjan"]),
    ("AFRICA", "Lagos, Algiers", "Africa/Lagos", ["Africa/Algiers", "Africa/Tunis"]),
    ("AFRICA", "Johannesburg", "Africa/Johannesburg", ["Africa/Harare", "Africa/Maputo"]),
    ("AFRICA", "Cairo", "Africa/Cairo", []),
    ("AFRICA", "Nairobi", "Africa/Nairobi", ["Africa/Addis_Ababa"]),
    ("AFRICA", "Mauritius", "Indian/Mauritius", []),
    ("ASIA", "Jerusalem", "Asia/Jerusalem", []),
    ("ASIA", "Beirut", "Asia/Beirut", []),
    ("ASIA", "Riyadh, Baghdad", "Asia/Riyadh", ["Asia/Baghdad", "Asia/Qatar", "Asia/Kuwait"]),
    ("ASIA", "Tehran", "Asia/Tehran", []),
    ("ASIA", "Dubai, Baku", "Asia/Dubai", ["Asia/Baku", "Asia/Tbilisi", "Asia/Yerevan"]),
    ("ASIA", "Kabul", "Asia/Kabul", []),
    ("ASIA", "Karachi, Tashkent", "Asia/Karachi", ["Asia/Tashkent"]),
    ("ASIA", "Delhi, Colombo", "Asia/Kolkata", ["Asia/Colombo"]),
    ("ASIA", "Kathmandu", "Asia/Kathmandu", []),
    ("ASIA", "Dhaka", "Asia/Dhaka", []),
    ("ASIA", "Yangon", "Asia/Yangon", []),
    ("ASIA", "Bangkok, Jakarta", "Asia/Bangkok", ["Asia/Jakarta", "Asia/Ho_Chi_Minh"]),
    ("ASIA", "Beijing, Singapore", "Asia/Shanghai",
     ["Asia/Singapore", "Asia/Hong_Kong", "Asia/Taipei", "Asia/Manila", "Asia/Kuala_Lumpur"]),
    ("ASIA", "Tokyo, Seoul", "Asia/Tokyo", ["Asia/Seoul"]),
    ("OCEANIA", "Perth", "Australia/Perth", []),
    ("OCEANIA", "Darwin", "Australia/Darwin", []),
    ("OCEANIA", "Adelaide", "Australia/Adelaide", ["Australia/Broken_Hill"]),
    ("OCEANIA", "Brisbane", "Australia/Brisbane", []),
    ("OCEANIA", "Sydney, Melbourne", "Australia/Sydney", ["Australia/Melbourne", "Australia/Hobart"]),
    ("OCEANIA", "Lord Howe Island", "Australia/Lord_Howe", []),
    ("OCEANIA", "Noumea", "Pacific/Noumea", []),
    ("OCEANIA", "Auckland, Wellington", "Pacific/Auckland", []),
    ("OCEANIA", "Fiji", "Pacific/Fiji", []),
    ("OCEANIA", "Chatham Islands", "Pacific/Chatham", []),
    ("OCEANIA", "Samoa, Tonga", "Pacific/Apia", ["Pacific/Tongatapu"]),
]


class Change(NamedTuple):
    """The nth weekday of a month (week 5 = last), at seconds after local midnight."""

    month: int
    week: int
    weekday: int  # 0 = Sunday
    seconds: int


class Zone(NamedTuple):
    """Offsets in seconds. The change times use the local time that ends at that moment."""

    standard: int
    shift: int
    start: Optional[Change]
    end: Optional[Change]


NAME = r"(?:<[^>]+>|[A-Za-z]+)"
DATE = r"M(\d+)\.(\d)\.(\d)(?:/(-?[\d:]+))?"
POSIX_RULE = re.compile(rf"^{NAME}([-+]?[\d:]+)(?:{NAME}([-+]?[\d:]+)?,{DATE},{DATE})?$")


def to_seconds(text: str) -> int:
    parts = [int(part) for part in text.lstrip("+-").split(":")] + [0, 0]
    seconds = parts[0] * 3600 + parts[1] * 60 + parts[2]
    return -seconds if text.startswith("-") else seconds


def read_zone(name: str) -> Zone:
    """Read the rule that applies from now on: the POSIX string at the end of the TZif file."""
    data = importlib.resources.files("tzdata.zoneinfo").joinpath(name).read_bytes()
    text = data.rstrip(b"\n").rsplit(b"\n", 1)[1].decode()
    match = POSIX_RULE.match(text)
    if match is None:
        raise ValueError(f"{name}: cannot read the rule '{text}'")
    groups = match.groups()
    standard = -to_seconds(groups[0])
    if groups[2] is None:
        return Zone(standard, 0, None, None)
    summer = -to_seconds(groups[1]) if groups[1] else standard + 3600
    start = Change(int(groups[2]), int(groups[3]), int(groups[4]), to_seconds(groups[5] or "2"))
    end = Change(int(groups[6]), int(groups[7]), int(groups[8]), to_seconds(groups[9] or "2"))
    if summer < standard:  # Ireland calls summer time its standard time
        return Zone(summer, standard - summer, end, start)
    return Zone(standard, summer - standard, start, end)


def change_time(year: int, change: Change, offset_before: int) -> int:
    first_weekday = (calendar.weekday(year, change.month, 1) + 1) % 7
    day = 1 + (change.weekday - first_weekday) % 7 + (change.week - 1) * 7
    while day > calendar.monthrange(year, change.month)[1]:
        day -= 7
    midnight = int(datetime(year, change.month, day, tzinfo=timezone.utc).timestamp())
    return midnight + change.seconds - offset_before


def rule_changes(zone: Zone) -> list[tuple[int, int]]:
    """All (UTC time, new offset) pairs the rule gives in the checked period."""
    if zone.start is None or zone.end is None:
        return []
    changes = []
    for year in range(CHECK_START.year, LAST_YEAR + 1):
        changes.append((change_time(year, zone.start, zone.standard), zone.standard + zone.shift))
        changes.append((change_time(year, zone.end, zone.standard + zone.shift), zone.standard))
    return sorted(change for change in changes if change[0] >= CHECK_START.timestamp())


def database_changes(name: str) -> tuple[int, list[tuple[int, int]]]:
    """Offset at the start and all changes found by asking the database itself."""
    zone = ZoneInfo(name)

    def offset(when: int) -> int:
        delta = datetime.fromtimestamp(when, zone).utcoffset()
        assert delta is not None
        return int(delta.total_seconds())

    step = int(timedelta(days=1).total_seconds())
    now = int(CHECK_START.timestamp())
    end = int(datetime(LAST_YEAR + 1, 1, 1, tzinfo=timezone.utc).timestamp())
    first = current = offset(now)
    changes = []
    while now < end:
        if offset(now + step) != current:
            low, high = now, now + step
            while high - low > 1:
                middle = (low + high) // 2
                low, high = (middle, high) if offset(middle) == current else (low, middle)
            current = offset(high)
            changes.append((high, current))
        now += step
    return first, [change for change in changes if change[0] < end]


def verified_zone(name: str) -> tuple[Zone, int, list[tuple[int, int]]]:
    zone = read_zone(name)
    first, expected = database_changes(name)
    actual = rule_changes(zone)
    if actual != expected or first not in (zone.standard, zone.standard + zone.shift):
        raise ValueError(f"{name}: the current rule does not match the database")
    if not actual and first != zone.standard:
        raise ValueError(f"{name}: wrong offset")
    if zone.standard % 900 or zone.shift % 900:
        raise ValueError(f"{name}: offset is not a multiple of 15 minutes")
    return zone, first, expected


def cpp_change(change: Optional[Change]) -> str:
    if change is None:
        return "NONE"
    return f"DstChange{{{change.month}U, {change.week}U, {change.weekday}U, {change.seconds // 60}}}"


def render() -> dict[Path, str]:
    names = [place[2] for place in PLACES]
    if len(set(names)) != len(names):
        raise ValueError("a place is listed twice")
    release = importlib.resources.files("tzdata").joinpath("zoneinfo/tzdata.zi").read_text().splitlines()[0]
    release = release.replace("# version ", "")
    header = f"// Generated by scripts/generate_time_zones.py from the IANA time zone database {release}. Do not edit.\n"

    rows = []
    sets: dict[tuple[tuple[int, int], ...], int] = {}
    places = []
    for region, label, name, same in PLACES:
        zone, first, changes = verified_zone(name)
        for other in same:
            if database_changes(other) != (first, changes):
                raise ValueError(f"{other} does not behave like {name}")
        rows.append(
            f'    {{"{name}", "{label}", TimeZoneRegion::{region},\n'
            f"     {{{zone.standard // 60}, {zone.shift // 60}, {cpp_change(zone.start)}, {cpp_change(zone.end)}}}}},"
        )
        index = -1
        if changes:
            index = sets.setdefault(tuple(changes), len(sets))
        places.append(f'    {{"{name}", {first // 60}, {index}}},')

    table = (
        header
        + "// clang-format off\n#include <utils/TimeZonePlaces.h>\n\n"
        + "namespace\n{\n    constexpr DstChange NONE{};\n} // namespace\n\n"
        + f"const std::array<TimeZonePlace, TIME_ZONE_PLACE_COUNT> TIME_ZONE_PLACES = {{{{\n"
        + "\n".join(rows)
        + "\n}};\n// clang-format on\n"
    )

    count = len(next(iter(sets)))
    blocks = []
    for changes in sets:
        if len(changes) != count:
            raise ValueError("places have a different number of changes")
        lines = []
        for start in range(0, count, 6):
            lines.append("     " + " ".join(f"{{{when}LL, {off // 60}}}," for when, off in changes[start : start + 6]))
        blocks.append("    {{\n" + "\n".join(lines) + "\n    }},")
    test = (
        header
        + "// clang-format off\n#ifndef TIME_ZONE_CHANGES_H\n#define TIME_ZONE_CHANGES_H\n\n"
        + "#include <array>\n#include <cstdint>\n\n"
        + "struct ExpectedChange\n{\n    int64_t time;\n    int16_t offsetMinutes;\n};\n\n"
        + "struct ExpectedPlace\n{\n    const char *name;\n    int16_t firstOffsetMinutes;\n"
        + "    int changeSet; // Index in EXPECTED_CHANGES, -1 = no daylight saving time\n};\n\n"
        + f"constexpr int64_t EXPECTED_FROM = {int(CHECK_START.timestamp())}LL;\n"
        + f"constexpr int64_t EXPECTED_UNTIL = "
        + f"{int(datetime(LAST_YEAR + 1, 1, 1, tzinfo=timezone.utc).timestamp())}LL;\n\n"
        + f"constexpr std::array<std::array<ExpectedChange, {count}>, {len(sets)}> EXPECTED_CHANGES = {{{{\n"
        + "\n".join(blocks)
        + f"\n}}}};\n\nconstexpr std::array<ExpectedPlace, {len(places)}> EXPECTED_PLACES = {{{{\n"
        + "\n".join(places)
        + "\n}};\n\n#endif // TIME_ZONE_CHANGES_H\n// clang-format on\n"
    )
    return {TABLE_FILE: table, TEST_FILE: test}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true", help="fail if the generated files are out of date")
    args = parser.parse_args()

    installed = importlib.metadata.version("tzdata")
    if installed != TZDATA_VERSION:
        print(f"tzdata {TZDATA_VERSION} is needed, found {installed}", file=sys.stderr)
        return 1
    import zoneinfo

    zoneinfo.reset_tzpath(to=[])  # Use the pinned package, not the system's database

    outdated = False
    for path, text in render().items():
        if args.check:
            if not path.exists() or path.read_text() != text:
                print(f"{path.relative_to(ROOT)} is out of date", file=sys.stderr)
                outdated = True
        else:
            path.write_text(text)
            print(f"wrote {path.relative_to(ROOT)}")
    return 1 if outdated else 0


if __name__ == "__main__":
    sys.exit(main())
