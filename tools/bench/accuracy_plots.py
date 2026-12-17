"""Inverted plot labels, small signed units, street maps, ribbons and mixed dashboards."""
import math
import random

from PIL import Image, ImageChops, ImageDraw

from accuracy_diagrams import Scene, lettering
from ocr_fixtures import Case


class PlotScene(Scene):
    """accuracy_diagrams.Scene with overlap checks, rotated panels, and split-contrast ink."""

    def __init__(self, size, paper):
        super().__init__(size, paper)
        self.panels = []

    def dash(self, x0, y0, x1, y1, fill, w=1, d=6, g=4):
        n = math.hypot(x1 - x0, y1 - y0)
        ux, uy = ((x1 - x0) / n, (y1 - y0) / n) if n > 0 else (0, 0)
        for p in range(0, int(n), d + g):
            e = min(n, p + d)
            self.draw.line((x0 + ux * p, y0 + uy * p, x0 + ux * e, y0 + uy * e), fill=fill, width=w)

    def poly(self, pts, colour, alpha):
        layer = Image.new('L', self.image.size, 0)
        ImageDraw.Draw(layer).polygon(pts, fill=round(255 * alpha))
        self.image.paste(colour, (0, 0, *self.image.size), layer)

    def grid(self, box, nx, ny, line, spine=None, fill=None):
        x0, y0, x1, y1 = box
        if fill:
            self.draw.rectangle(box, fill=fill, outline=line)
        for i in range(1, ny):
            y = round(y0 + i * (y1 - y0) / ny)
            self.draw.line((x0 + 1, y, x1 - 1, y), fill=line)
        for i in range(1, nx):
            x = round(x0 + i * (x1 - x0) / nx)
            self.draw.line((x, y0 + 1, x, y1 - 1), fill=line)
        if spine:
            self.draw.line(((x0, y0), (x0, y1), (x1, y1)), fill=spine, width=2)

    def put(self, x, y, text, px, angle=0, ink='#152d40', *, fam='segoeuib.ttf', pad=2, clip=None):
        g = lettering(text, px, angle, False, fam)
        if g.getextrema()[1] < 128:
            raise ValueError(f'Faint glyphs: {text!r}')
        w, h = g.size
        l, t = round(x - w / 2), round(y - h / 2)
        rx, ry, rw, rh = l - pad, t - pad, w + 2 * pad, h + 2 * pad
        if min(rx, ry, self.image.width - rx - rw, self.image.height - ry - rh) < 0:
            raise ValueError(f'Clipped label: {text!r}')
        if any(rx < ox + ow and ox < rx + rw and ry < oy + oh and oy < ry + rh for ox, oy, ow, oh in self.regions):
            raise ValueError(f'Overlapping region: {text!r}')
        self.image.paste(ink, (l, t, l + w, t + h), g)
        if clip:
            (cx0, cy0, cx1, cy1), alt = clip
            ix0, iy0, ix1, iy1 = max(l, cx0), max(t, cy0), min(l + w, cx1), min(t + h, cy1)
            if ix0 < ix1 and iy0 < iy1:
                self.image.paste(alt, (ix0, iy0, ix1, iy1), g.crop((ix0 - l, iy0 - t, ix1 - l, iy1 - t)))
        self.mask.paste(ImageChops.lighter(self.mask.crop((l, t, l + w, t + h)), g), (l, t))
        self.regions.append((rx, ry, rw, rh))
        self.lines.append(text)
        if angle % 360:
            self.panels.append(text)

    def puts(self, items, px=14, fam='segoeuib.ttf'):
        for x, y, text, ang, ink in items:
            self.put(x, y, text, px, ang, ink, fam=fam)

    def build(self, name, group):
        return Case(name, group, self.image, '\n'.join(self.lines),
                    ink_mask=self.mask if self.lines else None,
                    panels=tuple(self.panels), ink_regions=tuple(self.regions))


def round1():
    """Mixed rotation beyond 90 deg including full upside-down labels + control + blank radar."""
    lbls = ((300, 62, 'North wind'), (498, 132, 'East gust'), (498, 294, 'South swell'),
            (300, 368, 'Calm core'), (102, 294, 'West drift'), (102, 132, 'Outer peak'))
    for name, grp, angs in (('plot_rot_control', 'plot_beyond90_control', (0,) * 6),
                            ('plot_rot_upside_down', 'plot_beyond90', (0, -90, 180, 180, 90, 180)),
                            ('plot_rot_obtuse_mix', 'plot_beyond90', (180, -125, 145, -150, 120, 35))):
        s, cx, cy = PlotScene((600, 400), '#f6f8fb'), 300, 214
        for r, col in ((144, '#e2ebf5'), (104, '#edf3fa'), (64, '#f8fbff')):
            s.draw.ellipse((cx - r, cy - r, cx + r, cy + r), fill=col, outline='#9eb2c7', width=2)
        for k in range(8):
            a = math.radians(k * 45)
            s.draw.line((cx, cy, cx + 144 * math.cos(a), cy + 144 * math.sin(a)), fill='#b6c7d9')
        pts = [(cx + d * math.cos(math.radians(k * 45 - 90)), cy + d * math.sin(math.radians(k * 45 - 90)))
               for k, d in enumerate((122, 86, 134, 92, 118, 74, 108, 96))]
        s.poly(pts, '#2563eb', 0.24)
        s.draw.line(pts + [pts[0]], fill='#1d4ed8', width=3)
        s.put(300, 26, 'Sector Wind Rose', 20, 0, '#0f172a')
        s.puts([(x, y, t, a, '#1e293b') for (x, y, t), a in zip(lbls, angs, strict=True)], 15, 'arialbd.ttf')
        yield s.build(name, grp)
    s = PlotScene((620, 400), '#0f172a')
    s.grid((100, 64, 588, 336), 6, 4, '#243247', '#64748b', '#131d31')
    s.dash(102, 200, 586, 200, '#f43f5e', 2, 7, 5)
    s.draw.line([(102 + i * 16, 200 - 82 * math.sin(i * 0.22) * math.exp(-i * 0.03)) for i in range(31)], fill='#38bdf8', width=3)
    s.put(320, 26, 'Phase Inversion Sweep', 19, 0, '#f8fafc')
    s.puts(((48, 200, 'Phase deg', 180, '#38bdf8'), (192, 108, 'Peak gain', 135, '#93c5fd'),
            (350, 118, 'Notch filter', 180, '#fde68a'), (502, 118, 'Roll-off', -115, '#fca5a5'),
            (226, 286, 'Zero crossing', -160, '#6ee7b7'), (478, 284, 'Phase margin', 110, '#cbd5e1'),
            (344, 372, 'Frequency Band', 180, '#e2e8f0')), 15)
    yield s.build('plot_rot_bode_inverted', 'plot_beyond90')
    s, cx, cy, web = PlotScene((560, 380), '#111827'), 280, 190, []
    for r in (42, 84, 126, 156):
        s.draw.ellipse((cx - r, cy - r, cx + r, cy + r), outline='#334155', width=2)
    for k in range(12):
        a = math.radians(k * 30)
        s.draw.line((cx, cy, cx + 158 * math.cos(a), cy + 158 * math.sin(a)), fill='#2b3a4f')
        tx, ty, px, py = cx + 162 * math.cos(a), cy + 162 * math.sin(a), -7 * math.sin(a), 7 * math.cos(a)
        s.draw.line((tx - px, ty - py, tx + px, ty + py), fill='#94a3b8', width=2)
        web.append((cx + (55 + (k * 37) % 88) * math.cos(a), cy + (55 + (k * 37) % 88) * math.sin(a)))
    s.poly(web, '#14b8a6', 0.28)
    s.draw.line(web + [web[0]], fill='#2dd4bf', width=2)
    for x, y in web:
        s.draw.line(((x - 5, y - 5), (x + 5, y + 5)), fill='#f8fafc', width=2)
        s.draw.line(((x - 5, y + 5), (x + 5, y - 5)), fill='#f8fafc', width=2)
    yield s.build('plot_rot_blank_radar', 'plot_beyond90_control')


def round2():
    """Tiny rotated units, decimals and signs in charts + control + tick-clutter negative."""
    for name, grp, rot in (('plot_micro_control', 'plot_micro_control', False), ('plot_micro_slanted_ticks', 'plot_micro', True)):
        s = PlotScene((640, 400), '#f9fafb')
        s.grid((114, 58, 566, 294), 5, 4, '#e2e8f0', '#475569', '#ffffff')
        s.dash(116, 176, 564, 176, '#94a3b8', 1, 5, 4)
        pts = [(126 + i * 22, 176 - round(74 * math.sin(i * 0.34) * math.cos(i * 0.11))) for i in range(20)]
        s.draw.line(pts, fill='#1d4ed8', width=2)
        for x, y in pts[::3]:
            s.draw.ellipse((x - 3, y - 3, x + 3, y + 3), fill='#dc2626')
        s.put(320, 24, 'Amplifier Gain Response', 18, 0, '#0f172a')
        s.put(22 if rot else 160, 176 if rot else 44, 'Gain (dBm)', 12, 90 if rot else 0, '#1e3a8a', fam='arialbd.ttf')
        s.put(612 if rot else 520, 176 if rot else 44, 'Step 0.25 ms', 11, -90 if rot else 0, '#475569', fam='consolab.ttf')
        s.puts([(78, 58 + i * 59, v, 30 if rot else 0, '#334155') for i, v in enumerate(('+12.5', '+6.25', '0.00', '-6.25', '-12.5'))], 11, 'consolab.ttf')
        s.puts([(158 + i * 91, 336 if rot else 318, h, -45 if rot else 0, '#1e293b') for i, h in enumerate(('0.5 kHz', '1.2 kHz', '2.5 kHz', '5.0 kHz', '10.0 kHz'))], 11, 'consolab.ttf')
        s.put(340, 382, 'Carrier Frequency', 13, 0, '#0f172a')
        yield s.build(name, grp)
    s, mid = PlotScene((640, 400), '#0d1321'), 196
    s.grid((92, 54, 558, 338), 6, 4, '#1e293b', '#64748b', '#121a2c')
    s.draw.line((92, mid, 558, mid), fill='#cbd5e1', width=2)
    for i, (txt, dy) in enumerate((('+0.08', 22), ('-0.14', -34), ('+1.25', 86), ('-0.92', -74), ('+0.37', 48), ('-2.05', -98))):
        cx, (y0, y1) = 132 + i * 76, (mid - dy, mid) if dy > 0 else (mid, mid - dy)
        s.draw.rectangle((cx - 18, y0, cx + 18, y1), fill='#10b981' if dy > 0 else '#f43f5e')
        s.put(cx, (y0 - 26) if dy > 0 else (y1 + 26), txt, 11, 90 if dy > 0 else -90, '#a7f3d0' if dy > 0 else '#fda4af', fam='consolab.ttf')
    s.put(320, 24, 'Sensor Residual Error', 18, 0, '#f8fafc')
    s.puts(((28, 196, 'Delta (mV)', 90, '#38bdf8'), (606, 196, 'Drift (ppm)', -90, '#fbbf24')), 11, 'arialbd.ttf')
    s.puts([(132 + i * 76, 366, f'Ch{i + 1}', -45, '#cbd5e1') for i in range(6)], 11, 'consolab.ttf')
    yield s.build('plot_micro_vertical_signed', 'plot_micro')
    s = PlotScene((640, 400), '#fcfcfd')
    s.grid((86, 56, 594, 340), 6, 4, '#e5e7eb', '#4b5563', '#ffffff')
    s.draw.line([(96, 300), (190, 300), (190, 236), (310, 236), (310, 168), (450, 168), (450, 102), (576, 102)], fill='#0f766e', width=2)
    s.put(320, 24, 'Bench Attenuation Steps', 18, 0, '#111827')
    s.put(30, 198, 'Level (dB)', 11, 90, '#1e293b', fam='arialbd.ttf')
    s.puts(((146, 260, '-3.4 dB', 60, '#b91c1c'), (254, 194, '+0.75 V', -60, '#1d4ed8'), (376, 126, '0.02 ns', 75, '#0f766e'),
            (518, 144, '-0.50%', -75, '#7c3aed'), (252, 314, '1.6 mA', 45, '#334155'), (486, 266, '4.7 kOhm', -65, '#92400e')), 11, 'consolab.ttf')
    s.put(340, 374, 'Step Index', 12, 0, '#1f2937')
    yield s.build('plot_micro_steep_units', 'plot_micro')
    s, rng = PlotScene((580, 360), '#0f172a'), random.Random(20262)
    s.grid((44, 32, 536, 320), 8, 6, '#1e293b', '#64748b', '#131c2e')
    for x in range(52, 534, 12):
        s.draw.line((x, 320, x, 320 + (10 if (x - 44) % 48 == 0 else 5)), fill='#94a3b8')
        s.draw.line((x, 172, x, 180), fill='#475569')
    for y in range(40, 318, 12):
        s.draw.line((44 - (10 if (y - 32) % 48 == 0 else 5), y, 44, y), fill='#94a3b8')
    s.dash(46, 176, 534, 176, '#64748b', 1, 4, 4)
    for _ in range(28):
        x, y = rng.randrange(70, 510), rng.randrange(56, 296)
        s.draw.line((x - 4, y, x + 4, y), fill='#38bdf8')
        s.draw.line((x, y - 4, x, y + 4), fill='#38bdf8')
    yield s.build('plot_micro_tick_clutter', 'plot_micro_control')


def round3():
    """Map labels / tilted roads and partial clutter + matched control + unlabelled map."""
    lbls = ((132, 84, 'Cedar Park', 0, '#2c4a26'), (184, 152, 'Market Rd', 28, '#1f2937'), (374, 152, 'Station Ave', -34, '#1f2937'),
            (514, 178, 'Bridge Way', 52, '#5c3d0c'), (298, 318, 'Blue River', -14, '#17456b'), (174, 378, 'Quay St', -10, '#1f2937'))
    for name, grp, tilt in (('plot_map_control', 'plot_maps_control', False), ('plot_map_tilted_roads', 'plot_maps', True)):
        s = PlotScene((640, 420), '#ece7dc')
        s.draw.polygon([(0, 292), (195, 250), (410, 310), (640, 260), (640, 336), (410, 382), (185, 326), (0, 366)], fill='#a9cde2')
        s.draw.polygon([(38, 36), (206, 28), (224, 134), (56, 146)], fill='#cde0bc', outline='#9ab883')
        for b in ((256, 44, 304, 78), (336, 108, 382, 144), (470, 42, 526, 82), (108, 200, 154, 232), (484, 210, 538, 242)):
            s.draw.rectangle(b, fill='#dfd8ca', outline='#bdb3a0')
        for seg, w, col in (((24, 248, 360, 68), 11, '#ffffff'), ((196, 20, 526, 246), 10, '#ffffff'),
                            ((356, 404, 594, 102), 10, '#fff7d6'), ((38, 344, 316, 396), 8, '#ffffff')):
            s.draw.line(seg, fill='#9e9585', width=w + 2)
            s.draw.line(seg, fill=col, width=w)
        s.dash(22, 182, 616, 174, '#7c6f64', 2, 4, 6)
        for sx, sy in ((220, 144), (366, 134), (478, 248)):
            s.draw.ellipse((sx - 6, sy - 6, sx + 6, sy + 6), fill='#dc2626', outline='#ffffff', width=2)
        s.puts([(x, y, t, a if tilt else 0, c) for x, y, t, a, c in lbls], 14, 'arialbd.ttf')
        yield s.build(name, grp)
    s = PlotScene((640, 420), '#f3ead8')
    for cx, cy, ry, rs in ((190, 150, 0.65, (44, 82, 120, 160, 204)), (492, 276, 0.72, (36, 74, 114, 156))):
        for r in rs:
            s.draw.ellipse((cx - r, cy - round(r * ry), cx + r, cy + round(r * ry)), outline='#c7b28e', width=2)
        s.draw.polygon([(cx, cy - 9), (cx + 8, cy + 7), (cx - 8, cy + 7)], fill='#5c4028')
    s.draw.line([(20, 360), (150, 310), (290, 260), (420, 170), (540, 108), (620, 62)], fill='#4c96c8', width=4)
    s.dash(44, 62, 586, 368, '#8a4b2a', 2, 7, 5)
    s.puts(((190, 118, 'Lookout', 0, '#3b2918'), (294, 72, '580 m', -24, '#6e4e2e'), (134, 246, '420 m', 20, '#6e4e2e'),
            (332, 212, 'Ridge Trail', -30, '#6b2e14'), (506, 128, 'Pine Creek', 34, '#134e73'), (488, 336, 'North Pass', 16, '#3b2918')), 14, 'georgiab.ttf')
    yield s.build('plot_map_topo_contours', 'plot_maps')
    s = PlotScene((640, 420), '#111827')
    s.draw.polygon([(0, 0), (640, 0), (640, 96), (420, 122), (210, 82), (0, 110)], fill='#16283f')
    for x in range(40, 640, 72):
        s.draw.line((x, 110, x - 36, 420), fill='#1f2937', width=2)
    for pts, col, w in (([(30, 360), (260, 170), (590, 128)], '#38bdf8', 6),
                        ([(72, 130), (318, 250), (586, 372)], '#f59e0b', 6), ([(240, 408), (376, 116)], '#a78bfa', 5)):
        s.draw.line(pts, fill=col, width=w)
    for hx, hy in ((260, 170), (318, 250), (344, 186)):
        s.draw.ellipse((hx - 9, hy - 9, hx + 9, hy + 9), fill='#111827', outline='#f8fafc', width=3)
    s.puts(((140, 56, 'Harbor Way', 0, '#7dd3fc'), (150, 250, 'Ring Road', 40, '#e2e8f0'), (466, 142, 'Line 4', 8, '#38bdf8'),
            (456, 312, 'Canal St', -26, '#fde68a'), (292, 344, 'Oak Ave', 64, '#ddd6fe'), (122, 152, 'South Bridge', -26, '#fbbf24')), 14)
    yield s.build('plot_map_night_transit', 'plot_maps')
    s = PlotScene((580, 380), '#ebe5d8')
    s.draw.polygon([(0, 0), (190, 0), (150, 160), (0, 140)], fill='#bad6e6')
    for i in range(6):
        s.draw.line((30 + i * 95, 20, 90 + i * 78, 360), fill='#ffffff', width=7)
        s.draw.line((20, 46 + i * 58, 560, 26 + i * 56), fill='#d6cebe', width=3)
    s.draw.line((40, 330, 540, 64), fill='#6b7280', width=3)
    for k in range(24):
        x, y = 40 + 500 * k / 23, 330 - 266 * k / 23
        s.draw.line((x - 4, y - 7, x + 4, y + 7), fill='#6b7280', width=2)
    for bx, by in ((240, 70), (350, 120), (150, 240), (430, 250)):
        s.draw.rounded_rectangle((bx, by, bx + 34, by + 26), 6, fill='#1e3a5f', outline='#ffffff', width=2)
    s.draw.polygon([(520, 32), (532, 68), (520, 58), (508, 68)], fill='#334155')
    yield s.build('plot_map_unlabelled', 'plot_maps_control')


def round4():
    """Ribbon plots with contrasting baselines & gridlines + control + blank ribbon negative."""
    for name, grp, rich in (('plot_ribbon_control', 'plot_ribbons_control', False), ('plot_ribbon_contrast_bands', 'plot_ribbons', True)):
        s, box, xs = PlotScene((640, 400), '#f8fafc'), (84, 58, 604, 338), [86 + i * 26 for i in range(20)]
        s.grid(box, 6, 4, '#cbd5e1' if rich else '#e8edf2', '#334155', '#ffffff')
        mid = [(x, 198 + round(20 * math.sin(i * 0.42 + 0.7))) for i, x in enumerate(xs)]
        if rich:
            up = [(x, 120 + round(18 * math.sin(i * 0.45))) for i, x in enumerate(xs)]
            lo = [(x, 268 + round(16 * math.cos(i * 0.38))) for i, x in enumerate(xs)]
            s.draw.polygon(up + mid[::-1], fill='#13294b')
            s.draw.polygon(mid + lo[::-1], fill='#0d7377')
            s.draw.rectangle((86, 276, 320, 336), fill='#1e293b')
            s.poly(lo + [(xs[-1], 336), (xs[0], 336)], '#d97706', 0.25)
            s.grid(box, 6, 4, '#64748b')
            s.dash(86, 200, 602, 200, '#facc15', 3, 8, 5)
        else:
            s.draw.line(mid, fill='#0d7377', width=3)
        s.put(320, 24, 'Forecast Margin Ribbons', 18, 0, '#0f172a')
        s.puts([(54, 58 + i * 70, v, 0, '#334155') for i, v in enumerate(('+20', '+10', '0', '-10', '-20'))], 12, 'consolab.ttf')
        s.puts(((226, 152, 'Upper band', 0, '#f8fafc' if rich else '#13294b'), (452, 232, 'Core span', 0, '#ffffff' if rich else '#0d7377')), 14)
        s.put(320, 306, 'Zero shift', 14, 0, '#111827', clip=((86, 276, 320, 336), '#ffffff') if rich else None)
        s.puts([(126 + i * 86, 360, f'Q{i + 1}', 0, '#334155') for i in range(6)], 12, 'arialbd.ttf')
        yield s.build(name, grp)
    s, box, xs = PlotScene((640, 400), '#0b1120'), (86, 56, 606, 336), [88 + i * 26 for i in range(21)]
    s.grid(box, 6, 4, '#243247', '#64748b', '#111827')
    s.poly([(x, 210 - i * 6.5) for i, x in enumerate(xs)] + [(x, 214 + i * 5.2) for i, x in enumerate(xs)][::-1], '#0ea5e9', 0.25)
    s.poly([(x, 210 - i * 3.6) for i, x in enumerate(xs)] + [(x, 214 + i * 2.8) for i, x in enumerate(xs)][::-1], '#a855f7', 0.38)
    s.grid(box, 6, 4, '#334155')
    s.draw.line([(88, 212), (604, 198)], fill='#f8fafc', width=3)
    s.dash(88, 266, 604, 266, '#f43f5e', 2, 7, 5)
    s.put(320, 24, 'Quantile Spread Fan', 18, 0, '#f8fafc')
    s.puts([(56, 56 + i * 70, str(100 - i * 25), 0, '#cbd5e1') for i in range(5)], 12, 'consolab.ttf')
    s.puts(((430, 122, '90th pct', 14, '#7dd3fc'), (436, 184, 'Median', 2, '#ffffff'),
            (432, 248, '10th pct', -11, '#f0abfc'), (210, 294, 'Baseline 0.0', 0, '#fda4af')), 13)
    s.put(346, 368, 'Horizon Steps', 13, 0, '#e2e8f0')
    yield s.build('plot_ribbon_dark_fan', 'plot_ribbons')
    s, box, xs = PlotScene((640, 400), '#f4f6f9'), (66, 56, 604, 336), [68 + i * 28 for i in range(20)]
    bands = ([(x, 60) for x in xs], [(x, 126 + round(10 * math.sin(i * 0.4))) for i, x in enumerate(xs)],
             [(x, 196 + round(12 * math.cos(i * 0.35))) for i, x in enumerate(xs)],
             [(x, 268 + round(10 * math.sin(i * 0.5 + 1.0))) for i, x in enumerate(xs)], [(x, 334) for x in xs])
    for top, bot, col in zip(bands, bands[1:], ('#1e293b', '#f8fafc', '#b91c1c', '#0284c7')):
        s.draw.polygon(top + bot[::-1], fill=col)
    for i in range(1, 6):
        s.draw.line((66 + i * 90, 56, 66 + i * 90, 336), fill='#94a3b8')
    s.dash(426, 58, 426, 334, '#fde047', 2, 6, 4)
    s.draw.rectangle(box, outline='#334155', width=2)
    s.put(320, 24, 'Grid Mix Ribbon Strata', 18, 0, '#0f172a')
    s.puts(((200, 92, 'Solar', 0, '#f8fafc'), (200, 160, 'Wind', 0, '#0f172a'),
            (200, 232, 'Hydro', 0, '#ffffff'), (200, 302, 'Storage', 0, '#ffffff')), 14)
    s.puts(((456, 160, 'Cutover', 90, '#0f172a'), (540, 298, 'Peak load', -25, '#fef08a')), 13, 'arialbd.ttf')
    s.put(335, 368, 'Dispatch Hour', 13, 0, '#1e293b')
    yield s.build('plot_ribbon_stream_split', 'plot_ribbons')
    s, box, xs = PlotScene((580, 360), '#111827'), (36, 28, 544, 332), [38 + i * 28 for i in range(19)]
    s.grid(box, 10, 6, '#243247', '#64748b', '#162033')
    r1, r2, r3 = ([(x, y + round(a * fn(i * f))) for i, x in enumerate(xs)] for y, a, f, fn in
                  ((110, 24, 0.4, math.sin), (188, 28, 0.35, math.cos), (266, 18, 0.5, math.sin)))
    s.poly(r1 + r2[::-1], '#38bdf8', 0.36)
    s.poly(r2 + r3[::-1], '#f97316', 0.36)
    s.grid(box, 10, 6, '#334155')
    s.dash(38, 180, 542, 180, '#f8fafc', 2, 6, 4)
    for x, y in r2[::2]:
        s.draw.ellipse((x - 4, y - 4, x + 4, y + 4), fill='#fde047', outline='#111827')
    yield s.build('plot_ribbon_grid_only', 'plot_ribbons_control')


def round5():
    """Unseen mixed dashboard holdouts & non-text counterexamples."""
    s = PlotScene((680, 420), '#eef2f6')
    for b in ((18, 16, 212, 114), (228, 16, 422, 114), (438, 16, 662, 114), (18, 130, 422, 398), (438, 130, 662, 398)):
        s.draw.rounded_rectangle(b, 8, fill='#ffffff', outline='#cbd5e1')
    s.grid((86, 174, 398, 318), 5, 3, '#e2e8f0', '#475569')
    for i, h in enumerate((48, 86, 72, 116, 64)):
        s.draw.rectangle((98 + i * 58, 318 - h, 126 + i * 58, 318), fill='#2563eb')
    for span, col in (((0, 360), '#e2e8f0'), ((-90, 155), '#0d9488')):
        s.draw.arc((498, 166, 602, 270), *span, fill=col, width=12)
    for rx, col in ((638, '#e2e8f0'), (574, '#1d4ed8')):
        s.draw.rounded_rectangle((462, 326, rx, 362), 6, fill=col)
    s.puts(((115, 42, 'Uptime', 0, '#64748b'), (325, 42, 'Latency', 0, '#64748b')), 13, 'trebucbd.ttf')
    s.puts(((115, 80, '99.4%', 0, '#0f172a'), (325, 80, '14.2 ms', 0, '#0f766e'), (550, 218, '68%', 0, '#0f172a')), 22, 'consolab.ttf')
    s.puts(((550, 66, 'Cluster OK', 0, '#166534'), (220, 152, 'Weekly Queue Load', 0, '#0f172a')), 15)
    s.put(48, 246, 'Load', 13, 90, '#1e293b', fam='arialbd.ttf')
    s.puts([(112 + i * 58, 346, d, -45, '#334155') for i, d in enumerate(('Mon', 'Tue', 'Wed', 'Thu', 'Fri'))], 12, 'consolab.ttf')
    s.put(550, 344, 'Sync 64%', 13, 0, '#1e293b', clip=((462, 326, 574, 362), '#ffffff'))
    yield s.build('plot_dash_ops_light', 'plot_dashboard')

    s = PlotScene((680, 420), '#0b1220')
    for b in ((18, 66, 412, 266), (428, 66, 662, 266), (18, 282, 662, 402)):
        s.draw.rounded_rectangle(b, 8, fill='#131d31', outline='#2c3c55')
    for b, fill, edge in (((464, 18, 536, 48), '#14532d', '#22c55e'), ((550, 18, 662, 48), '#451a03', '#f59e0b')):
        s.draw.rounded_rectangle(b, 6, fill=fill, outline=edge)
    s.grid((52, 92, 356, 238), 5, 3, '#22314a', '#64748b')
    pts = [(56 + i * 30, 196 - (i * 19) % 82) for i in range(11)]
    s.poly(pts + [(356, 238), (56, 238)], '#38bdf8', 0.22)
    s.draw.line(pts, fill='#38bdf8', width=2)
    s.draw.ellipse((492, 114, 598, 220), outline='#475569', width=3)
    s.draw.line((545, 167, 576, 136), fill='#f43f5e', width=3)
    s.put(148, 34, 'Node Telemetry', 19, 0, '#f8fafc')
    s.puts(((500, 33, 'OK', 0, '#86efac'), (606, 33, '3 WARN', 0, '#fde68a')), 13, 'consolab.ttf')
    s.puts(((162, 126, 'Peak 88 W', 35, '#7dd3fc'), (386, 166, 'Throttle', -90, '#fda4af')), 13, 'arialbd.ttf')
    s.puts(((545, 96, 'North', 0, '#e2e8f0'), (545, 240, 'South', 180, '#fde68a')), 12)
    for i, (k, v, c) in enumerate((('CPU', '+4.1%', '#4ade80'), ('MEM', '-0.8%', '#fca5a5'), ('NET', '+1.5%', '#38bdf8'), ('IO', '-0.3%', '#fbbf24'))):
        s.put(98 + i * 160, 316, k, 13, 0, '#94a3b8', fam='consolab.ttf')
        s.put(98 + i * 160, 362, v, 17, 0, c, fam='consolab.ttf')
    yield s.build('plot_dash_ops_dark', 'plot_dashboard')

    s = PlotScene((620, 380), '#111622')
    for i in range(12):
        for y in range(210 - (30 + (i * 29) % 110), 210, 12):
            s.draw.rectangle((32 + i * 20, y, 44 + i * 20, y + 7), fill='#22c55e' if y > 130 else '#f59e0b')
    for i in range(10):
        x, y0, y1 = 300 + i * 28, 92 + (i * 17) % 44, 152 + (i * 23) % 52
        s.draw.line((x, y0 - 16, x, y1 + 16), fill='#94a3b8', width=2)
        s.draw.rectangle((x - 6, y0, x + 6, y1), fill='#38bdf8' if i % 2 else '#f43f5e')
    for r in range(4):
        for c in range(24):
            s.draw.ellipse((34 + c * 23, 244 + r * 18, 42 + c * 23, 252 + r * 18), fill='#64748b' if (r + c) % 3 else '#38bdf8')
    s.puts(((310, 34, 'Monitor idle', 0, '#f8fafc'), (310, 348, 'Status ready', 0, '#cbd5e1')), 17)
    yield s.build('plot_dash_caption_clutter', 'plot_dashboard')

    s = PlotScene((620, 380), '#0f172a')
    for b in ((18, 18, 296, 182), (314, 18, 602, 182), (18, 198, 602, 362)):
        s.draw.rounded_rectangle(b, 8, fill='#182235', outline='#334155', width=2)
    s.draw.line([(36 + i * 16, 140 - (i * 23) % 86) for i in range(16)], fill='#38bdf8', width=3)
    for span, col in (((130, 40), '#334155'), ((130, 320), '#10b981')):
        s.draw.arc((400, 42, 516, 158), *span, fill=col, width=14)
    for k in range(8):
        a = math.radians(140 + k * 28)
        s.draw.line((458 + 38 * math.cos(a), 100 + 38 * math.sin(a), 458 + 48 * math.cos(a), 100 + 48 * math.sin(a)), fill='#cbd5e1', width=2)
    for i in range(14):
        s.draw.rectangle((44 + i * 38, 340 - (28 + (i * 37) % 104), 64 + i * 38, 340), fill='#6366f1' if i % 2 else '#f59e0b')
    for i in range(3):
        s.draw.line((550, 36 + i * 9, 582, 36 + i * 9), fill='#94a3b8', width=3)
    yield s.build('plot_counter_widgets_dark', 'plot_counterexample')

    s, x = PlotScene((620, 380), '#f8fafc'), 136
    for seg, w in ((((48, 32), (48, 346)), 4), (((92, 32), (92, 346)), 4), (((446, 258), (562, 258)), 2), (((504, 200), (504, 316)), 2)):
        s.draw.line(seg, fill='#334155' if w == 4 else '#64748b', width=w)
    for y in range(48, 340, 24):
        s.draw.line((48, y, 92, y), fill='#334155', width=3)
    for w in (3, 7, 2, 5, 4, 8, 2, 6, 3, 5, 7, 2, 4, 6):
        s.draw.rectangle((x, 42, x + w, 156), fill='#1e293b')
        x += w + 5
    for k in range(5):
        s.draw.line([(350 + k * 46, 62), (368 + k * 46, 98), (350 + k * 46, 134)], fill='#0f766e', width=4)
    s.draw.line([(136 + i * 24, 248 + (20 if i % 2 else -20)) for i in range(12)], fill='#b91c1c', width=3)
    for r in (18, 34, 50):
        s.draw.ellipse((504 - r, 258 - r, 504 + r, 258 + r), outline='#1d4ed8', width=3)
    for i in range(8):
        s.dash(136, 312 + i * 6, 412, 312 + i * 6, '#475569', 1, 8, 6)
    yield s.build('plot_counter_glyphlike_light', 'plot_counterexample')
