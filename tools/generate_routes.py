#!/usr/bin/env python3
"""Build main/routes_data.h for the Routes app from Kyiv's open transit data.

For every (route, from stop, to stop) leg in LEGS below it picks the route
direction whose shape passes the "from" stop before the "to" stop, keeps that
shape up to the "from" stop, and estimates the route's average speed from the
timetable. The device then projects live vehicle positions onto these shapes
to estimate arrival times at the "from" stop.

Sources (CC-BY-4.0, Kyiv City open data portal, data.kyivcity.gov.ua):
  static GTFS   http://193.23.225.211:8002/export-gtfs-static
  stop points   gis.kyivcity.gov.ua .../KYIV_API/transport_public/FeatureServer/0
Real-time feed used by the device: http://193.23.225.214:732/api/realtime

Usage: python tools/generate_routes.py [gtfs.zip]   (downloads the zip if omitted)
"""

import csv
import io
import json
import math
import sys
import urllib.parse
import urllib.request
import zipfile
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUTPUT = ROOT / "main" / "routes_data.h"
GTFS_URL = "http://193.23.225.211:8002/export-gtfs-static"
STOPS_URL = ("https://gis.kyivcity.gov.ua/server/rest/services/KYIV_API/"
             "transport_public/FeatureServer/0/query")

# Stops: (name shown on screen, names of its points in the city GIS layer).
HOME_BUS = ("бул. Тараса Шевченка", ["бульв. Тараса Шевченка"])
HOME_TROLLEY = ("Пл. Українських Героїв", ["ст. м. «Площа Українських Героїв» (посадка)",
                                           "ст. м. «Площа Українських Героїв»"])
OFFICE = ("Повітрофлотський шляхопровід", ["Повітрофлотський шляхопровід"])
# A stop this close to the start of a route line is near a terminus: the
# inbound line (ending within TERMINUS_GAP_M of that start) is chained in
# front, so vehicles still arriving at the terminus are counted.
CHAIN_WITHIN_M = 2000
TERMINUS_GAP_M = 300

# (label on screen, GTFS route_id, kind, group): group 0 = to the office, 1 = home.
ROUTES = [("118д", "3_743", "bus"), ("4", "2_43", "trolley"), ("5", "2_54", "trolley"),
          ("7", "2_56", "trolley"), ("8", "2_58", "trolley"), ("17", "2_14", "trolley")]
GROUPS = [("To office", lambda kind: HOME_BUS if kind == "bus" else HOME_TROLLEY, lambda kind: OFFICE),
          ("To home", lambda kind: OFFICE, lambda kind: HOME_BUS if kind == "bus" else HOME_TROLLEY)]

LAT0 = 50.45  # local equirectangular projection centre (Kyiv)
M_PER_DEG = 111320.0
MAX_STOP_OFFSET_M = 90  # a stop must lie this close to the route shape


def xy(lat, lon):
    return (lon * M_PER_DEG * math.cos(math.radians(LAT0)), lat * M_PER_DEG)


def project(pts, cum, p):
    """Distance along the polyline of the closest point to p, and how far p is from it."""
    best = (1e18, 0.0)
    for i in range(len(pts) - 1):
        (ax, ay), (bx, by) = pts[i], pts[i + 1]
        dx, dy = bx - ax, by - ay
        L2 = dx * dx + dy * dy
        t = 0.0 if L2 == 0 else max(0.0, min(1.0, ((p[0] - ax) * dx + (p[1] - ay) * dy) / L2))
        qx, qy = ax + t * dx, ay + t * dy
        d = math.hypot(p[0] - qx, p[1] - qy)
        if d < best[0]:
            best = (d, cum[i] + t * math.sqrt(L2))
    return best[1], best[0]


def load_stop_points():
    points = defaultdict(list)
    for offset in range(0, 8000, 2000):
        query = urllib.parse.urlencode({
            "where": "1=1", "outFields": "name", "outSR": "4326", "resultOffset": offset,
            "resultRecordCount": 2000, "f": "json"})
        # The GIS server refuses Python's default User-Agent.
        request = urllib.request.Request(f"{STOPS_URL}?{query}",
                                         headers={"User-Agent": "Mozilla/5.0 DidUsyk-tools"})
        with urllib.request.urlopen(request, timeout=60) as r:
            features = json.load(r).get("features", [])
        for f in features:
            g = f["geometry"]
            points[f["attributes"]["name"]].append(xy(g["y"], g["x"]))
        if len(features) < 2000:
            break
    return points


def c_string(text):
    """C string literal of the text in Windows-1251, the font's encoding."""
    out = ""
    after_escape = False
    for b in text.encode("cp1251"):
        if b >= 0x80 or b in (0x22, 0x5C):
            out += "\\x%02X" % b
            after_escape = True
        else:
            if after_escape and chr(b) in "0123456789abcdefABCDEF":
                out += '""'  # stop the hex escape from swallowing this digit
            out += chr(b)
            after_escape = False
    return '"' + out + '"'


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    if len(sys.argv) > 1:
        data = Path(sys.argv[1]).read_bytes()
    else:
        with urllib.request.urlopen(GTFS_URL, timeout=120) as r:
            data = r.read()
    z = zipfile.ZipFile(io.BytesIO(data))

    def rd(name):
        return csv.DictReader(io.TextIOWrapper(z.open(name), "utf-8-sig"))

    feed = next(rd("feed_info.txt"))
    wanted = {rid for _, rid, _ in ROUTES}
    # Main shape per route direction: the longest shape used by that direction.
    shape_ids = defaultdict(set)
    trip_shape = {}
    for t in rd("trips.txt"):
        if t["route_id"] in wanted:
            shape_ids[(t["route_id"], t["direction_id"])].add(t["shape_id"])
            trip_shape[t["trip_id"]] = t["shape_id"]
    raw = defaultdict(list)
    for r in rd("shapes.txt"):
        raw[r["shape_id"]].append((int(r["shape_pt_sequence"]), float(r["shape_pt_lat"]),
                                   float(r["shape_pt_lon"])))
    shapes = {}
    for sid, rows in raw.items():
        pts = [xy(la, lo) for _, la, lo in sorted(rows)]
        cum = [0.0]
        for a, b in zip(pts, pts[1:]):
            cum.append(cum[-1] + math.hypot(b[0] - a[0], b[1] - a[1]))
        shapes[sid] = (pts, cum)
    # Average speed per shape from the timetable (first to last stop).
    times = defaultdict(list)
    for st in rd("stop_times.txt"):
        if st["trip_id"] in trip_shape and st["arrival_time"]:
            h, m, s = map(int, st["arrival_time"].split(":"))
            times[st["trip_id"]].append(h * 3600 + m * 60 + s)
    speeds = defaultdict(list)
    for tid, ts in times.items():
        sid = trip_shape[tid]
        if sid in shapes and len(ts) > 1 and max(ts) > min(ts):
            speeds[sid].append(shapes[sid][1][-1] / (max(ts) - min(ts)))

    stop_points = load_stop_points()
    legs = []
    for g, (_, from_name, to_name) in enumerate(GROUPS):
        for label, rid, kind in ROUTES:
            src_stop, dst_stop = from_name(kind), to_name(kind)
            src = [p for n in src_stop[1] for p in stop_points[n]]
            dst = [p for n in dst_stop[1] for p in stop_points[n]]
            if not src or not dst:
                sys.exit(f"stop not found: {src_stop[0]} / {dst_stop[0]}")
            best = None
            for direction in ("0", "1"):
                for sid in shape_ids[(rid, direction)]:
                    pts, cum = shapes[sid]
                    a = min((project(pts, cum, p)[::-1] for p in src))  # (offset, along)
                    b = min((project(pts, cum, p)[::-1] for p in dst))
                    if a[0] > MAX_STOP_OFFSET_M or b[0] > MAX_STOP_OFFSET_M or a[1] >= b[1]:
                        continue
                    if best is None or cum[-1] > best[3]:
                        best = (sid, direction, a[1], cum[-1])
            if best is None:
                sys.exit(f"no direction of {label} goes {src_stop[0]} -> {dst_stop[0]}")
            sid, direction, stop_along, _ = best
            pts, cum = shapes[sid]
            keep = [i for i in range(len(pts)) if cum[i] <= stop_along + 1] or [0]
            keep.append(min(keep[-1] + 1, len(pts) - 1))
            line = [pts[i] for i in keep]
            chained = ""
            if stop_along < CHAIN_WITHIN_M:
                # Longest inbound line of the other direction ending near this start.
                other = "1" if direction == "0" else "0"
                inbound = None
                for isid in shape_ids[(rid, other)]:
                    ipts, icum = shapes[isid]
                    gap = math.hypot(ipts[-1][0] - pts[0][0], ipts[-1][1] - pts[0][1])
                    if gap < TERMINUS_GAP_M and (inbound is None or icum[-1] > shapes[inbound][1][-1]):
                        inbound = isid
                if inbound is not None:
                    ipts, icum = shapes[inbound]
                    gap = math.hypot(ipts[-1][0] - pts[0][0], ipts[-1][1] - pts[0][1])
                    line = ipts + line
                    stop_along += icum[-1] + gap
                    chained = f" (+ inbound {inbound})"
            sp = sorted(speeds[sid])
            speed = sp[len(sp) // 2] if sp else 5.0
            legs.append(dict(label=label, kind=kind, rid=rid, group=g, shape=sid,
                             pts=line, stop=stop_along, speed=speed))
            print(f"{GROUPS[g][0]:9} {label:5} shape {sid:10} stop at {stop_along:7.0f} m, "
                  f"{len(line)} pts, {speed * 3.6:4.1f} km/h{chained}")

    out = [
        "// Generated by tools/generate_routes.py. Do not edit.",
        f"// Kyiv open data (CC-BY-4.0): GTFS feed version {feed.get('feed_version', '?')}.",
        "#ifndef READER_ROUTES_DATA_H_",
        "#define READER_ROUTES_DATA_H_",
        "",
        "#include <cstdint>",
        "",
        "namespace routes {",
        "",
        f"constexpr double kLat0 = {LAT0};  // projection centre: x = lon*cos(lat0)*m, y = lat*m",
        f"constexpr double kMetresPerDegree = {M_PER_DEG};",
        "",
        "struct Point {",
        "    float x, y;  // metres in the local projection",
        "};",
        "",
        "struct Leg {",
        "    const char* label;     // route number as shown",
        "    const char* route_id;  // GTFS route_id in the real-time feed",
        "    bool trolley;",
        "    uint8_t group;         // index into kGroups",
        "    const Point* shape;    // route line up to (and just past) the stop",
        "    uint16_t points;",
        "    float stop_along;      // metres along the shape to the stop",
        "    float speed;           // typical speed in m/s, stops included",
        "};",
        "",
        "struct Group {",
        "    const char* title;",
        "    const char* from;  // display glyphs (Windows-1251)",
        "    const char* to;",
        "};",
        "",
    ]
    for i, leg in enumerate(legs):
        coords = ", ".join(f"{{{x:.1f}f, {y:.1f}f}}" for x, y in leg["pts"])
        out.append(f"inline constexpr Point kShape{i}[] = {{{coords}}};")
    out.append("")
    out.append("inline constexpr Leg kLegs[] = {")
    for i, leg in enumerate(legs):
        out.append(f'    {{{c_string(leg["label"])}, "{leg["rid"]}", {str(leg["kind"] == "trolley").lower()}, '
                   f'{leg["group"]}, kShape{i}, {len(leg["pts"])}, {leg["stop"]:.1f}f, {leg["speed"]:.2f}f}},')
    out.append("};")
    out.append("")
    out.append("inline constexpr Group kGroups[] = {")
    for title, f, t in GROUPS:
        froms = " / ".join(dict.fromkeys([f("bus")[0], f("trolley")[0]]))
        tos = " / ".join(dict.fromkeys([t("bus")[0], t("trolley")[0]]))
        out.append(f"    {{\"{title}\", {c_string(froms)}, {c_string(tos)}}},")
    out += ["};", "", "}  // namespace routes", "", "#endif  // READER_ROUTES_DATA_H_", ""]
    OUTPUT.write_text("\n".join(out), encoding="utf-8")
    print(f"wrote {OUTPUT}")


if __name__ == "__main__":
    main()
