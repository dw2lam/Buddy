"""Front-view case geometry from buddy_case.py, as a C header for the simulator.
Run: ~/.buddy-cadenv/bin/python simulator/ws175/case_geom.py "<Final Project folder>" > simulator/ws175/src/sim_case_geom.h
Everything in mm, board-centred (the screen's centre), +y up."""
import math, sys
import numpy as np
sys.path.insert(0, sys.argv[1])
import buddy_case as bc
egg = bc.trace_reference()
lay = bc.solve_layout(egg)
cy = lay.board_y
front = egg.points(lay.scale, 180)
back = bc.with_loop(egg.points(lay.scale, 360), bc.DEPTH - bc.LOOP_CREST_FROM_BACK, bc.DEPTH)
def wall_r(ang):
    from shapely.geometry import LineString, Point, Polygon
    poly = Polygon(egg.points(lay.scale, 720)); a = math.radians(ang)
    ray = LineString([(0, cy), (80 * math.cos(a), cy + 80 * math.sin(a))])
    return float(poly.exterior.intersection(ray).distance(Point(0, cy)))
def arr(name, pts):
    body = ",\n    ".join(f"{{{x:.2f}f, {y - cy:.2f}f}}" for x, y in pts)
    return f"static const float {name}[][2] = {{\n    {body}\n}};\n"
out = ["/* Generated from the case CAD (Final Project/buddy_case.py) by case_geom.py.",
       f" * Scale {lay.scale:.3f}, body {lay.width:.1f} x {lay.height:.1f} mm. mm, board-centred, +y up. */",
       "#pragma once", arr("CASE_FRONT", front), arr("CASE_BACK", back),
       arr("CASE_BUTTONS", lay.buttons),
       f"#define CASE_BTN_CAP_D {bc.BTN_CAP_D}f", f"#define CASE_BTN_FLANGE_D {bc.CAP_FLANGE_D}f",
       f"#define CASE_WINDOW_D {bc.WINDOW_D:.2f}f", f"#define CASE_GLASS_D {bc.GLASS_D}f", f"#define CASE_SCREEN_D {bc.SCREEN_D}f",
       f"#define CASE_HALO_R {bc.HALO_R}f", f"#define CASE_LINE_Y {bc.LINE_Y - cy:.2f}f", f"#define CASE_LINE_W {bc.LINE_W}f",
       f"#define CASE_LOOP_Y {bc.LOOP_HOLE_Y - cy:.2f}f", f"#define CASE_LOOP_D {bc.LOOP_HOLE}f",
       f"#define CASE_PLUNGER_D {bc.PLUNGER_D}f",
       f"#define CASE_PWR_ANG {bc.SIDE_SW_ANG['pwr']}f", f"#define CASE_PWR_R {wall_r(bc.SIDE_SW_ANG['pwr']):.2f}f",
       f"#define CASE_BOOT_ANG {bc.SIDE_SW_ANG['boot']}f", f"#define CASE_BOOT_R {wall_r(bc.SIDE_SW_ANG['boot']):.2f}f",
       f"#define CASE_USB_R {wall_r(180):.2f}f", f"#define CASE_USB_W {bc.USB_TUNNEL[1]}f",
       f"#define CASE_TF_R {wall_r(0):.2f}f", f"#define CASE_TF_W {bc.TF_SLOT_W}f",
       f"#define CASE_FILLET {bc.FILLET_FRONT}f"]
print("\n".join(out))
