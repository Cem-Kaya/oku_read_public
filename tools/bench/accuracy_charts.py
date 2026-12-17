"""Chart labels with text-only coverage masks and matched rotation controls."""
from functools import lru_cache
import math
import os
from pathlib import Path
import random

from PIL import Image, ImageChops, ImageDraw, ImageFont

from ocr_fixtures import Case

SUPERSAMPLE = 4

# Pinned standard Windows TrueType fonts (no external assets, no bitmap fallback).
PINNED_FONTS = {
    'segoe': 'segoeui.ttf',
    'segoe_bold': 'segoeuib.ttf',
    'arial': 'arial.ttf',
    'arial_bold': 'arialbd.ttf',
    'consola': 'consola.ttf',
    'consola_bold': 'consolab.ttf',
    'georgia': 'georgia.ttf',
    'georgia_bold': 'georgiab.ttf',
}


@lru_cache(maxsize=64)
def _load_font(style: str, px: int) -> ImageFont.FreeTypeFont:
    filename = PINNED_FONTS[style]
    path = Path(os.environ['WINDIR']) / 'Fonts' / filename
    if not path.is_file():
        raise FileNotFoundError(f'Pinned local font missing: {path}')
    return ImageFont.truetype(str(path), px)


def _hex_rgb(colour: str) -> tuple[int, int, int]:
    colour = colour.lstrip('#')
    if len(colour) != 6:
        raise ValueError(f'Expected 6-digit hex colour, got {colour!r}')
    return int(colour[0:2], 16), int(colour[2:4], 16), int(colour[4:6], 16)


def _dashed_line(draw: ImageDraw.ImageDraw, x0: float, y0: float, x1: float, y1: float,
                 fill: str | tuple[int, int, int], *, width: int = 1, dash: int = 6, gap: int = 4) -> None:
    dx, dy = x1 - x0, y1 - y0
    length = math.hypot(dx, dy)
    if length <= 0:
        return
    ux, uy = dx / length, dy / length
    pos = 0.0
    step = dash + gap
    while pos < length:
        end = min(length, pos + dash)
        draw.line((x0 + ux * pos, y0 + uy * pos, x0 + ux * end, y0 + uy * end), fill=fill, width=width)
        pos += step


def _diamond(draw: ImageDraw.ImageDraw, cx: float, cy: float, r: float, fill: str, outline: str) -> None:
    pts = [(cx, cy - r), (cx + r, cy), (cx, cy + r), (cx - r, cy)]
    draw.polygon(pts, fill=fill, outline=outline)


def _triangle(draw: ImageDraw.ImageDraw, cx: float, cy: float, r: float, fill: str, outline: str) -> None:
    pts = [(cx, cy - r), (cx + r * 0.92, cy + r * 0.78), (cx - r * 0.92, cy + r * 0.78)]
    draw.polygon(pts, fill=fill, outline=outline)


def _hatched_rect(image: Image.Image, box: tuple[int, int, int, int], *,
                  tint: str, alpha: float, stripe: str, spacing: int = 10, width: int = 1) -> None:
    """Blend a translucent band and diagonal hatching into RGB only (never ink_mask)."""
    x0, y0, x1, y1 = box
    w, h = x1 - x0, y1 - y0
    if w <= 0 or h <= 0:
        return
    patch = image.crop((x0, y0, x1, y1))
    overlay = Image.new('RGB', (w, h), _hex_rgb(tint))
    blended = Image.blend(patch, overlay, alpha)
    pdraw = ImageDraw.Draw(blended)
    for offset in range(-h, w + h, spacing):
        pdraw.line((offset, h, offset + h, 0), fill=stripe, width=width)
    image.paste(blended, (x0, y0))


def _shaded_polygon(image: Image.Image, points: list[tuple[float, float]], colour: str, alpha: float) -> None:
    """Alpha-blend a shaded confidence band or area fill onto RGB only."""
    mask = Image.new('L', image.size, 0)
    ImageDraw.Draw(mask).polygon(points, fill=round(255 * alpha))
    image.paste(_hex_rgb(colour), (0, 0, image.width, image.height), mask)


class ChartCanvas:
    """Deterministic RGB chart canvas with exact text-only L ink_mask and non-overlapping ink_regions."""

    def __init__(self, name: str, group: str, width: int, height: int, background: str):
        self.name = name
        self.group = group
        self.width = width
        self.height = height
        self.image = Image.new('RGB', (width, height), background)
        self.draw = ImageDraw.Draw(self.image)
        self.mask = Image.new('L', (width, height), 0)
        self.regions: list[tuple[int, int, int, int]] = []
        self.labels: list[str] = []
        self.rotated: list[str] = []

    def add_text(self, text: str, x: float, y: float, *, style: str = 'segoe', px: int = 14,
                 colour: str = '#111827', angle: float = 0.0, anchor: str = 'mm') -> tuple[int, int, int, int]:
        """Render supersampled horizontal/rotated text into RGB + ink_mask and record its reading order.

        ``angle`` uses PIL counter-clockwise degrees: +90 reads bottom-to-top,
        -90 reads top-to-bottom, +45 slants upward to the right, -60 slants
        downward to the right.
        """
        if not text.strip():
            raise ValueError(f'Empty text in {self.name}')
        scale = SUPERSAMPLE
        face = _load_font(style, px * scale)
        probe = ImageDraw.Draw(Image.new('L', (1, 1), 0))
        l, t, r, b = probe.textbbox((0, 0), text, font=face, anchor='lt')
        tw, th = r - l, b - t
        if tw <= 0 or th <= 0:
            raise ValueError(f'Zero-area text {text!r} in {self.name}')

        tight = Image.new('L', (tw, th), 0)
        ImageDraw.Draw(tight).text((-l, -t), text, font=face, fill=255, anchor='lt')

        h_anchor, v_anchor = anchor[0], anchor[1]
        lx = {'l': 0.0, 'm': tw * 0.5, 'r': float(tw)}[h_anchor]
        ly = {'t': 0.0, 'm': th * 0.5, 'b': float(th)}[v_anchor]

        # Build an oversized square buffer whose side is a multiple of 8*scale so
        # pivot P = side // 2 maps to exact integer P // scale after downsampling.
        radius = math.ceil(math.hypot(max(lx, tw - lx), max(ly, th - ly))) + 8 * scale
        unit = 2 * scale
        half = ((radius + unit - 1) // unit) * unit
        side = 2 * half
        buf = Image.new('L', (side, side), 0)
        buf.paste(tight, (half - round(lx), half - round(ly)))

        norm_angle = angle % 360
        if norm_angle != 0:
            buf = buf.rotate(angle, resample=Image.Resampling.BICUBIC, center=(half, half))

        small = buf.resize((side // scale, side // scale), Image.Resampling.LANCZOS)
        bbox = small.getbbox()
        if bbox is None:
            raise ValueError(f'Invisible text {text!r} in {self.name}')
        bx0, by0, bx1, by1 = bbox
        stamp = small.crop(bbox)
        if stamp.getextrema()[1] < 128:
            raise ValueError(f'Text stroke too faint (<128) for {text!r} in {self.name}')

        pivot_1x = half // scale
        x0 = round(x - (pivot_1x - bx0))
        y0 = round(y - (pivot_1x - by0))
        sw, sh = stamp.size
        x1, y1 = x0 + sw, y0 + sh

        if x0 < 0 or y0 < 0 or x1 > self.width or y1 > self.height:
            raise ValueError(
                f'Clipped label {text!r} in {self.name}: rect={(x0, y0, sw, sh)} canvas={(self.width, self.height)}'
            )
        for rx, ry, rw, rh in self.regions:
            if x0 < rx + rw and rx < x1 and y0 < ry + rh and ry < y1:
                raise ValueError(
                    f'Overlapping ink_region for {text!r} in {self.name}: '
                    f'{(x0, y0, sw, sh)} overlaps {(rx, ry, rw, rh)}'
                )

        self.image.paste(_hex_rgb(colour), (x0, y0, x1, y1), stamp)
        existing = self.mask.crop((x0, y0, x1, y1))
        self.mask.paste(ImageChops.lighter(existing, stamp), (x0, y0))
        rect = (int(x0), int(y0), int(sw), int(sh))
        self.regions.append(rect)
        self.labels.append(text)
        if angle:
            self.rotated.append(text)
        return rect

    def to_case(self) -> Case:
        return Case(
            name=self.name,
            group=self.group,
            image=self.image,
            reference='\n'.join(self.labels),
            ink_mask=self.mask,
            panels=tuple(self.rotated),
            ink_regions=tuple(self.regions),
        )


# Pair 1: Vertical Y-axis title control vs +90 deg CCW vertical Y-axis title

def _build_line_axis_case(*, vertical_y_title: bool) -> Case:
    name = 'line_axis_vertical_90' if vertical_y_title else 'line_axis_horizontal'
    group = 'axis_vertical' if vertical_y_title else 'axis_control'
    c = ChartCanvas(name, group, 960, 600, '#f8fafc')
    d = c.draw

    px0, py0, px1, py1 = 122, 128, 916, 492
    d.rectangle((px0, py0, px1, py1), fill='#ffffff', outline='#cbd5e1', width=1)

    # Horizontal major & minor gridlines
    for val in range(50, 400, 100):
        gy = round(py1 - (val / 400.0) * (py1 - py0))
        d.line((px0 + 1, gy, px1 - 1, gy), fill='#f1f5f9', width=1)
    y_ticks = (400, 300, 200, 100, 0)
    for val in y_ticks:
        gy = round(py1 - (val / 400.0) * (py1 - py0))
        if 0 < val < 400:
            d.line((px0 + 1, gy, px1 - 1, gy), fill='#e2e8f0', width=1)
        d.line((px0 - 6, gy, px0, gy), fill='#475569', width=1)

    months = ('Jan', 'Mar', 'May', 'Jul', 'Sep', 'Nov')
    xs = [round(px0 + (i + 0.5) * (px1 - px0) / len(months)) for i in range(len(months))]
    for gx in xs:
        d.line((gx, py0 + 1, gx, py1 - 1), fill='#edf2f7', width=1)
        d.line((gx, py1, gx, py1 + 6), fill='#475569', width=1)

    # Axis spines
    d.line((px0, py0, px0, py1), fill='#475569', width=2)
    d.line((px0, py1, px1, py1), fill='#475569', width=2)

    # Two series with realistic 12-point trajectories
    demand_vals = (242, 228, 255, 274, 308, 356, 378, 364, 318, 286, 268, 294)
    solar_vals = (68, 95, 148, 202, 262, 310, 326, 298, 234, 165, 104, 72)
    s_xs = [px0 + (i + 0.5) * (px1 - px0) / len(demand_vals) for i in range(len(demand_vals))]

    def y_map(v: float) -> float:
        return py1 - (v / 400.0) * (py1 - py0)

    demand_pts = [(x, y_map(v)) for x, v in zip(s_xs, demand_vals, strict=True)]
    solar_pts = [(x, y_map(v)) for x, v in zip(s_xs, solar_vals, strict=True)]
    d.line(demand_pts, fill='#1d4ed8', width=3)
    d.line(solar_pts, fill='#d97706', width=3)
    for x, y in demand_pts:
        d.ellipse((x - 5, y - 5, x + 5, y + 5), fill='#1d4ed8', outline='#ffffff', width=2)
    for x, y in solar_pts:
        _diamond(d, x, y, 5.5, fill='#d97706', outline='#ffffff')

    # Legend swatches (non-text clutter)
    d.line((620, 74, 646, 74), fill='#1d4ed8', width=3)
    d.ellipse((629, 70, 637, 78), fill='#1d4ed8', outline='#ffffff', width=1)
    d.line((766, 74, 792, 74), fill='#d97706', width=3)
    _diamond(d, 779, 74, 4.5, fill='#d97706', outline='#ffffff')

    # Text in exact reading order (identical reference across horizontal & vertical variants)
    c.add_text('Monthly Grid Demand and Solar Output', 44, 24, style='segoe_bold', px=20, colour='#0f172a', anchor='lt')
    c.add_text('Regional substation telemetry, 2026', 44, 54, style='segoe', px=13, colour='#475569', anchor='lt')
    c.add_text('Grid Demand', 654, 74, style='segoe', px=13, colour='#1e293b', anchor='lm')
    c.add_text('Solar Output', 800, 74, style='segoe', px=13, colour='#1e293b', anchor='lm')

    if vertical_y_title:
        c.add_text('Peak Load (MW)', 36, (py0 + py1) / 2, style='segoe_bold', px=15, colour='#1e293b',
                   angle=90, anchor='mm')
    else:
        c.add_text('Peak Load (MW)', px0, py0 - 14, style='segoe_bold', px=15, colour='#1e293b',
                   angle=0, anchor='lb')

    for val in y_ticks:
        gy = py1 - (val / 400.0) * (py1 - py0)
        c.add_text(str(val), px0 - 14, gy, style='segoe', px=13, colour='#334155', anchor='rm')

    for gx, label in zip(xs, months, strict=True):
        c.add_text(label, gx, py1 + 16, style='segoe', px=13, colour='#334155', anchor='mt')

    c.add_text('Billing Month', (px0 + px1) / 2, 558, style='segoe_bold', px=15, colour='#1e293b', anchor='mm')
    return c.to_case()


# Case 3: Dark dual-axis telemetry chart (+90 deg left, -90 deg right)

def _build_dual_axis_vertical_dark() -> Case:
    c = ChartCanvas('dual_axis_vertical_dark', 'axis_vertical', 1040, 620, '#0f172a')
    d = c.draw
    rng = random.Random(202603)

    px0, py0, px1, py1 = 128, 118, 912, 502
    d.rectangle((px0, py0, px1, py1), fill='#111c2e', outline='#334155', width=1)

    left_ticks = (20, 16, 12, 8, 4)
    right_ticks = (400, 300, 200, 100, 0)
    for i in range(len(left_ticks)):
        gy = round(py0 + i * (py1 - py0) / (len(left_ticks) - 1))
        if 0 < i < len(left_ticks) - 1:
            d.line((px0 + 1, gy, px1 - 1, gy), fill='#1e293b', width=1)
        d.line((px0 - 6, gy, px0, gy), fill='#64748b', width=1)
        d.line((px1, gy, px1 + 6, gy), fill='#64748b', width=1)

    times = ('00:00', '04:00', '08:00', '12:00', '16:00', '20:00')
    txs = [round(px0 + i * (px1 - px0) / (len(times) - 1)) for i in range(len(times))]
    for gx in txs:
        if px0 < gx < px1:
            d.line((gx, py0 + 1, gx, py1 - 1), fill='#1e293b', width=1)
        d.line((gx, py1, gx, py1 + 6), fill='#64748b', width=1)

    # Noisy dual series (37 samples)
    n_pts = 37
    frame_pts, power_pts = [], []
    for i in range(n_pts):
        t = i / (n_pts - 1)
        x = px0 + t * (px1 - px0)
        ms = 8.4 + 3.2 * math.sin(t * 7.2) + 2.4 * math.exp(-((t - 0.68) / 0.12) ** 2) + rng.uniform(-0.8, 0.8)
        ms = max(4.8, min(15.2, ms))
        watts = 185 + 75 * math.sin(t * 4.5 - 0.6) + 85 * math.exp(-((t - 0.66) / 0.14) ** 2) + rng.uniform(-14, 14)
        watts = max(70, min(375, watts))
        fy = py1 - ((ms - 4.0) / 16.0) * (py1 - py0)
        wy = py1 - (watts / 400.0) * (py1 - py0)
        frame_pts.append((x, fy))
        power_pts.append((x, wy))

    # Translucent area under frame-time series
    area_pts = [(px0, float(py1)), *frame_pts, (px1, float(py1))]
    _shaded_polygon(c.image, area_pts, '#0ea5e9', 0.16)

    # Dashed 16.7 ms frame-budget threshold line
    budget_y = py1 - ((16.7 - 4.0) / 16.0) * (py1 - py0)
    _dashed_line(d, px0 + 2, budget_y, px1 - 2, budget_y, '#f43f5e', width=2, dash=8, gap=5)

    d.line(frame_pts, fill='#38bdf8', width=2)
    d.line(power_pts, fill='#f59e0b', width=2)
    for i in range(0, n_pts, 6):
        fx, fy = frame_pts[i]
        wx, wy = power_pts[i]
        d.ellipse((fx - 4, fy - 4, fx + 4, fy + 4), fill='#38bdf8', outline='#0f172a', width=1)
        d.rectangle((wx - 3.5, wy - 3.5, wx + 3.5, wy + 3.5), fill='#f59e0b', outline='#0f172a', width=1)

    # Spines
    d.line((px0, py0, px0, py1), fill='#64748b', width=2)
    d.line((px1, py0, px1, py1), fill='#64748b', width=2)
    d.line((px0, py1, px1, py1), fill='#64748b', width=2)

    # Legend swatches
    d.line((612, 74, 638, 74), fill='#38bdf8', width=3)
    d.line((784, 74, 810, 74), fill='#f59e0b', width=3)

    # Text in exact reading order
    c.add_text('Render Latency vs Board Power', 46, 22, style='segoe_bold', px=20, colour='#f8fafc', anchor='lt')
    c.add_text('Continuous stress trace, 4K display', 46, 52, style='segoe', px=13, colour='#94a3b8', anchor='lt')
    c.add_text('P95 Frame Time', 646, 74, style='segoe', px=13, colour='#38bdf8', anchor='lm')
    c.add_text('Board Power', 818, 74, style='segoe', px=13, colour='#f59e0b', anchor='lm')

    c.add_text('Frame Time (ms)', 36, (py0 + py1) / 2, style='segoe_bold', px=15, colour='#38bdf8',
               angle=90, anchor='mm')
    for i, val in enumerate(left_ticks):
        gy = py0 + i * (py1 - py0) / (len(left_ticks) - 1)
        c.add_text(str(val), px0 - 14, gy, style='consola', px=13, colour='#cbd5e1', anchor='rm')

    c.add_text('16.7 ms budget', px0 + 18, budget_y - 8, style='segoe_bold', px=13, colour='#fda4af', anchor='lb')

    for i, val in enumerate(right_ticks):
        gy = py0 + i * (py1 - py0) / (len(right_ticks) - 1)
        c.add_text(str(val), px1 + 14, gy, style='consola', px=13, colour='#cbd5e1', anchor='lm')
    c.add_text('GPU Power (W)', 1004, (py0 + py1) / 2, style='segoe_bold', px=15, colour='#f59e0b',
               angle=-90, anchor='mm')

    for gx, label in zip(txs, times, strict=True):
        c.add_text(label, gx, py1 + 16, style='consola', px=13, colour='#cbd5e1', anchor='mt')
    c.add_text('Elapsed Session Time', (px0 + px1) / 2, 576, style='segoe_bold', px=15, colour='#e2e8f0', anchor='mm')
    return c.to_case()


# Pair 2: Grouped bar chart with matched horizontal vs +45 deg slanted X ticks

def _build_bar_ticks_case(*, slanted_45: bool) -> Case:
    name = 'bar_ticks_slanted_45' if slanted_45 else 'bar_ticks_horizontal'
    group = 'ticks_slanted' if slanted_45 else 'ticks_control'
    c = ChartCanvas(name, group, 1020, 620, '#ffffff')
    d = c.draw

    px0, py0, px1, py1 = 104, 128, 976, 444
    d.rectangle((px0, py0, px1, py1), fill='#fbfcfe', outline='#cbd5e1', width=1)

    y_ticks = (100, 75, 50, 25, 0)
    for val in y_ticks:
        gy = round(py1 - (val / 100.0) * (py1 - py0))
        if 0 < val < 100:
            d.line((px0 + 1, gy, px1 - 1, gy), fill='#e2e8f0', width=1)
        d.line((px0 - 6, gy, px0, gy), fill='#475569', width=1)

    categories = ('North Hub', 'East Port', 'West Rail', 'South Bay', 'Central', 'Harbor')
    inbound = (42, 68, 54, 81, 63, 77)
    outbound = (36, 59, 48, 72, 55, 69)
    n = len(categories)
    slot_w = (px1 - px0) / n
    bar_w = 34
    bar_gap = 6
    centers = []
    bar_tops = []

    for i, (in_v, out_v) in enumerate(zip(inbound, outbound, strict=True)):
        cx = px0 + (i + 0.5) * slot_w
        centers.append(cx)
        d.line((round(cx), py1, round(cx), py1 + 6), fill='#475569', width=1)

        in_top = round(py1 - (in_v / 100.0) * (py1 - py0))
        out_top = round(py1 - (out_v / 100.0) * (py1 - py0))
        in_x0 = round(cx - bar_gap / 2 - bar_w)
        out_x0 = round(cx + bar_gap / 2)
        d.rectangle((in_x0, in_top, in_x0 + bar_w, py1), fill='#2563eb', outline='#1d4ed8', width=1)
        d.rectangle((out_x0, out_top, out_x0 + bar_w, py1), fill='#0d9488', outline='#0f766e', width=1)
        bar_tops.append((in_x0 + bar_w / 2, in_top))

    d.line((px0, py0, px0, py1), fill='#475569', width=2)
    d.line((px0, py1, px1, py1), fill='#475569', width=2)

    # Legend swatches
    d.rectangle((734, 67, 750, 81), fill='#2563eb', outline='#1d4ed8')
    d.rectangle((856, 67, 872, 81), fill='#0d9488', outline='#0f766e')

    # Text in exact reading order (identical reference across horizontal & 45-deg variants)
    c.add_text('Quarterly Freight Volume by Terminal', 44, 24, style='arial_bold', px=20, colour='#0f172a', anchor='lt')
    c.add_text('Containerized throughput across six ports', 44, 54, style='arial', px=13, colour='#475569', anchor='lt')
    c.add_text('Inbound', 758, 74, style='arial', px=13, colour='#1e293b', anchor='lm')
    c.add_text('Outbound', 880, 74, style='arial', px=13, colour='#1e293b', anchor='lm')
    c.add_text('Metric Tons (k)', px0, py0 - 14, style='arial_bold', px=14, colour='#1e293b', anchor='lb')

    for val in y_ticks:
        gy = py1 - (val / 100.0) * (py1 - py0)
        c.add_text(str(val), px0 - 14, gy, style='arial', px=13, colour='#334155', anchor='rm')

    for (bx, top_y), val in zip(bar_tops, inbound, strict=True):
        c.add_text(str(val), bx, top_y - 6, style='arial_bold', px=12, colour='#1e3a8a', anchor='mb')

    for cx, label in zip(centers, categories, strict=True):
        if slanted_45:
            c.add_text(label, cx + 6, py1 + 16, style='arial', px=14, colour='#1e293b', angle=45, anchor='rt')
        else:
            c.add_text(label, cx, py1 + 18, style='arial', px=14, colour='#1e293b', angle=0, anchor='mt')

    c.add_text('Freight Terminal', (px0 + px1) / 2, 584, style='arial_bold', px=15, colour='#0f172a', anchor='mm')
    return c.to_case()


# Case 6: Dark stacked hatched bar chart with -60 deg slanted date ticks + 90 deg Y-axis

def _build_bar_ticks_slanted_60_dark() -> Case:
    c = ChartCanvas('bar_ticks_slanted_60_dark', 'ticks_slanted', 1060, 640, '#12161f')
    d = c.draw

    px0, py0, px1, py1 = 120, 114, 1016, 444
    d.rectangle((px0, py0, px1, py1), fill='#171d29', outline='#2e3a4e', width=1)

    for val in (12.5, 37.5, 62.5, 87.5):
        gy = round(py1 - (val / 100.0) * (py1 - py0))
        d.line((px0 + 1, gy, px1 - 1, gy), fill='#1d2534', width=1)
    y_ticks = (100, 75, 50, 25, 0)
    for val in y_ticks:
        gy = round(py1 - (val / 100.0) * (py1 - py0))
        if 0 < val < 100:
            d.line((px0 + 1, gy, px1 - 1, gy), fill='#273245', width=1)
        d.line((px0 - 6, gy, px0, gy), fill='#64748b', width=1)

    dates = (
        '2026-01-15', '2026-02-15', '2026-03-15', '2026-04-15',
        '2026-05-15', '2026-06-15', '2026-07-15', '2026-08-15',
    )
    mobile_vals = (34, 41, 38, 47, 52, 49, 58, 61)
    desktop_vals = (19, 22, 25, 24, 21, 26, 23, 27)
    slot_w = (px1 - px0) / len(dates)
    bar_w = 48
    centers = []

    for i, (m_v, d_v) in enumerate(zip(mobile_vals, desktop_vals, strict=True)):
        cx = px0 + (i + 0.5) * slot_w
        centers.append(cx)
        d.line((round(cx), py1, round(cx), py1 + 6), fill='#64748b', width=1)
        if i + 1 < len(dates):
            mx = round(cx + slot_w * 0.5)
            d.line((mx, py1, mx, py1 + 3), fill='#475569', width=1)

        bx0 = round(cx - bar_w / 2)
        bx1 = bx0 + bar_w
        m_top = round(py1 - (m_v / 100.0) * (py1 - py0))
        tot_top = round(py1 - ((m_v + d_v) / 100.0) * (py1 - py0))
        d.rectangle((bx0, m_top, bx1, py1), fill='#2563eb', outline='#60a5fa', width=1)
        d.rectangle((bx0, tot_top, bx1, m_top), fill='#1e3a5f', outline='#38bdf8', width=1)
        _hatched_rect(c.image, (bx0 + 1, tot_top + 1, bx1 - 1, m_top - 1),
                      tint='#38bdf8', alpha=0.18, stripe='#7dd3fc', spacing=8, width=1)

    # Dashed target line at 80k
    target_y = py1 - (80.0 / 100.0) * (py1 - py0)
    _dashed_line(d, px0 + 2, target_y, px1 - 2, target_y, '#f97316', width=2, dash=8, gap=5)

    d.line((px0, py0, px0, py1), fill='#64748b', width=2)
    d.line((px0, py1, px1, py1), fill='#64748b', width=2)

    # Legend swatches
    d.rectangle((776, 65, 792, 79), fill='#2563eb', outline='#60a5fa')
    d.rectangle((894, 65, 910, 79), fill='#1e3a5f', outline='#38bdf8')
    _hatched_rect(c.image, (895, 66, 909, 78), tint='#38bdf8', alpha=0.22, stripe='#7dd3fc', spacing=6, width=1)

    # Text in exact reading order
    c.add_text('Active Accounts by Release Window', 44, 22, style='segoe_bold', px=20, colour='#f1f5f9', anchor='lt')
    c.add_text('Bi-monthly snapshots, hatched segment denotes desktop', 44, 52, style='segoe', px=13,
               colour='#94a3b8', anchor='lt')
    c.add_text('Mobile', 800, 72, style='segoe', px=13, colour='#cbd5e1', anchor='lm')
    c.add_text('Desktop', 918, 72, style='segoe', px=13, colour='#cbd5e1', anchor='lm')

    c.add_text('Daily Active Users (k)', 36, (py0 + py1) / 2, style='segoe_bold', px=15, colour='#e2e8f0',
               angle=90, anchor='mm')
    for val in y_ticks:
        gy = py1 - (val / 100.0) * (py1 - py0)
        c.add_text(str(val), px0 - 14, gy, style='consola', px=13, colour='#9fb0c7', anchor='rm')

    c.add_text('Target 80k', px0 + 16, target_y - 8, style='segoe_bold', px=13, colour='#fdba74', anchor='lb')

    for cx, label in zip(centers, dates, strict=True):
        c.add_text(label, cx - 6, py1 + 14, style='consola', px=13, colour='#a5b4c8', angle=-60, anchor='lt')

    c.add_text('Snapshot Date', (px0 + px1) / 2, 606, style='segoe_bold', px=15, colour='#e2e8f0', anchor='mm')
    return c.to_case()


# Pair 3: Scatter/regression plot with matched horizontal vs diagonal annotations

def _build_scatter_angled_case(*, diagonal: bool) -> Case:
    name = 'scatter_angled_diagonal' if diagonal else 'scatter_angled_horizontal'
    group = 'chart_angled' if diagonal else 'angled_control'
    c = ChartCanvas(name, group, 1040, 640, '#fdfcfa')
    d = c.draw
    rng = random.Random(202607)

    px0, py0, px1, py1 = 128, 126, 992, 524
    pw, ph = px1 - px0, py1 - py0
    d.rectangle((px0, py0, px1, py1), fill='#ffffff', outline='#cbd5e1', width=1)

    def x_map(v: float) -> float:
        return px0 + (v / 100.0) * pw

    def y_map(v: float) -> float:
        return py1 - (v / 100.0) * ph

    # Shaded confidence band along linear fit y = 0.84*x + 1.2 (drawn first so gridlines show faintly)
    band_upper = [(x_map(v), y_map(min(100.0, 0.84 * v + 11.2))) for v in range(0, 101, 10)]
    band_lower = [(x_map(v), y_map(max(0.0, 0.84 * v - 8.8))) for v in range(100, -1, -10)]
    _shaded_polygon(c.image, band_upper + band_lower, '#bfdbfe', 0.36)

    # Gridlines & tick marks
    ticks = (0, 20, 40, 60, 80, 100)
    for val in ticks:
        gx, gy = round(x_map(val)), round(y_map(val))
        if 0 < val < 100:
            d.line((px0 + 1, gy, px1 - 1, gy), fill='#e5e7eb', width=1)
            d.line((gx, py0 + 1, gx, py1 - 1), fill='#e5e7eb', width=1)
        d.line((px0 - 6, gy, px0, gy), fill='#4b5563', width=1)
        d.line((gx, py1, gx, py1 + 6), fill='#4b5563', width=1)

    # Three reference lines matching the exact screen angles of the diagonal annotations
    # 1) Upper tolerance line: steeper upward slope (+36 deg screen angle)
    _dashed_line(d, x_map(8), y_map(26), x_map(56), y_map(100), '#b45309', width=2, dash=7, gap=5)
    # 2) Linear fit line: y = 0.84*x + 1.2 (~21 deg in screen space)
    fit_x0, fit_y0 = x_map(0), y_map(1.2)
    fit_x1, fit_y1 = x_map(100), y_map(85.2)
    d.line((fit_x0, fit_y0, fit_x1, fit_y1), fill='#1d4ed8', width=2)
    fit_angle_deg = math.degrees(math.atan2(fit_y0 - fit_y1, fit_x1 - fit_x0))
    # 3) Thermal roll-off boundary: downward slope (-22 deg screen angle)
    _dashed_line(d, x_map(58), y_map(46), x_map(98), y_map(9), '#be123c', width=2, dash=5, gap=4)

    # Annotation centers chosen in open corridors cleanly beside each line
    # so neither the horizontal control nor the diagonal variant is sliced by lines.
    ann_upper = (x_map(22), y_map(76))
    ann_fit = (x_map(46), y_map(26))
    ann_roll = (x_map(74), y_map(16))
    keepouts = [
        (ann_upper[0] - 96, ann_upper[1] - 60, ann_upper[0] + 96, ann_upper[1] + 60),
        (ann_fit[0] - 112, ann_fit[1] - 46, ann_fit[0] + 112, ann_fit[1] + 46),
        (ann_roll[0] - 98, ann_roll[1] - 42, ann_roll[0] + 98, ann_roll[1] + 42),
    ]

    # Deterministic scatter markers (identical in both horizontal & diagonal cases)
    for i in range(64):
        xv = 4.0 + (i / 63.0) * 92.0 + rng.uniform(-1.5, 1.5)
        xv = max(3.0, min(97.0, xv))
        batch_b = i % 2 == 1
        drift = -4.0 if (batch_b and xv > 72) else 0.0
        yv = 0.84 * xv + 1.2 + drift + rng.gauss(0.0, 5.2)
        yv = max(3.0, min(96.0, yv))
        sx, sy = x_map(xv), y_map(yv)
        if any(kx0 <= sx <= kx1 and ky0 <= sy <= ky1 for kx0, ky0, kx1, ky1 in keepouts):
            continue
        if batch_b:
            _triangle(d, sx, sy, 5.0, fill='#0d9488', outline='#ffffff')
        else:
            d.ellipse((sx - 4.5, sy - 4.5, sx + 4.5, sy + 4.5), fill='#2563eb', outline='#ffffff', width=1)

    d.line((px0, py0, px0, py1), fill='#4b5563', width=2)
    d.line((px0, py1, px1, py1), fill='#4b5563', width=2)

    # Legend swatches
    d.ellipse((762, 69, 772, 79), fill='#2563eb', outline='#1d4ed8')
    _triangle(d, 888, 74, 5.5, fill='#0d9488', outline='#0f766e')

    # Text in exact reading order (identical reference across horizontal & diagonal variants)
    c.add_text('Sensor Calibration Drift', 46, 22, style='georgia_bold', px=21, colour='#111827', anchor='lt')
    c.add_text('Bench sweep across two transducer lots', 46, 52, style='georgia', px=14, colour='#4b5563', anchor='lt')
    c.add_text('Batch A', 780, 74, style='arial', px=13, colour='#1f2937', anchor='lm')
    c.add_text('Batch B', 902, 74, style='arial', px=13, colour='#1f2937', anchor='lm')

    if diagonal:
        c.add_text('Measured Voltage (mV)', 38, (py0 + py1) / 2, style='arial_bold', px=15, colour='#111827',
                   angle=90, anchor='mm')
    else:
        c.add_text('Measured Voltage (mV)', px0, py0 - 14, style='arial_bold', px=15, colour='#111827',
                   angle=0, anchor='lb')

    for val in reversed(ticks):
        c.add_text(str(val), px0 - 14, y_map(val), style='arial', px=13, colour='#374151', anchor='rm')

    c.add_text('Upper tolerance +15%', ann_upper[0], ann_upper[1], style='arial_bold', px=14, colour='#92400e',
               angle=36 if diagonal else 0, anchor='mm')
    c.add_text('Linear fit y = 0.84x + 1.2', ann_fit[0], ann_fit[1], style='arial_bold', px=14, colour='#1e40af',
               angle=round(fit_angle_deg, 1) if diagonal else 0, anchor='mm')
    c.add_text('Thermal roll-off zone', ann_roll[0], ann_roll[1], style='arial_bold', px=14, colour='#9f1239',
               angle=-22 if diagonal else 0, anchor='mm')

    for val in ticks:
        c.add_text(str(val), x_map(val), py1 + 16, style='arial', px=13, colour='#374151', anchor='mt')
    c.add_text('Input Current (mA)', (px0 + px1) / 2, 594, style='arial_bold', px=15, colour='#111827', anchor='mm')
    return c.to_case()


# Case 9: Financial waterfall chart with mixed angles (+90, -45, -16, 0 deg)

def _build_waterfall_mixed_angles() -> Case:
    c = ChartCanvas('waterfall_mixed_angles', 'chart_angled', 1040, 640, '#f9fafb')
    d = c.draw

    px0, py0, px1, py1 = 122, 114, 996, 446
    d.rectangle((px0, py0, px1, py1), fill='#ffffff', outline='#cbd5e1', width=1)

    def y_map(v: float) -> float:
        return py1 - (v / 100.0) * (py1 - py0)

    y_ticks = (100, 80, 60, 40, 20, 0)
    for val in y_ticks:
        gy = round(y_map(val))
        if 0 < val < 100:
            d.line((px0 + 1, gy, px1 - 1, gy), fill='#e5e7eb', width=1)
        d.line((px0 - 6, gy, px0, gy), fill='#475569', width=1)

    steps = (
        ('Base 2025', 0.0, 62.0, '62.0', '#1e3a5f', '#1e3a5f'),
        ('Cloud Ops', 62.0, 80.4, '+18.4', '#0f766e', '#0f766e'),
        ('Hardware', 80.4, 90.0, '+9.6', '#0f766e', '#0f766e'),
        ('Licensing', 90.0, 83.8, '-6.2', '#dc2626', '#b91c1c'),
        ('Staffing', 83.8, 95.3, '+11.5', '#0f766e', '#0f766e'),
        ('Savings', 95.3, 80.5, '-14.8', '#dc2626', '#b91c1c'),
        ('Final 2026', 0.0, 80.5, '80.5', '#1e3a5f', '#1e3a5f'),
    )
    slot_w = (px1 - px0) / len(steps)
    bar_w = 56
    centers = []
    bar_label_pos = []

    for i, (_, v0, v1, val_str, fill, ink) in enumerate(steps):
        cx = px0 + (i + 0.5) * slot_w
        centers.append(cx)
        d.line((round(cx), py1, round(cx), py1 + 6), fill='#475569', width=1)
        bx0 = round(cx - bar_w / 2)
        bx1 = bx0 + bar_w
        top_v, bot_v = max(v0, v1), min(v0, v1)
        ty, by = round(y_map(top_v)), round(y_map(bot_v))
        d.rectangle((bx0, ty, bx1, by), fill=fill, outline='#0f172a', width=1)
        bar_label_pos.append((cx, ty - 7, val_str, ink))

        # Dashed connector to next step
        if i + 1 < len(steps):
            next_cx = px0 + (i + 1.5) * slot_w
            next_bx0 = round(next_cx - bar_w / 2)
            cy_conn = round(y_map(v1))
            _dashed_line(d, bx1 + 1, cy_conn, next_bx0 - 1, cy_conn, '#94a3b8', width=1, dash=4, gap=3)

    # Vertical dashed milestone dividers
    m1_x = round((centers[1] + centers[2]) / 2)
    m2_x = round((centers[4] + centers[5]) / 2)
    _dashed_line(d, m1_x, py0 + 4, m1_x, py1 - 2, '#94a3b8', width=1, dash=5, gap=4)
    _dashed_line(d, m2_x, py0 + 4, m2_x, py1 - 2, '#94a3b8', width=1, dash=5, gap=4)

    # Leader line pointing from angled callout toward Cloud Ops bar
    d.line((254, 178, 281, 205), fill='#0f766e', width=2)
    d.polygon([(286, 210), (276, 207), (283, 200)], fill='#0f766e')

    d.line((px0, py0, px0, py1), fill='#475569', width=2)
    d.line((px0, py1, px1, py1), fill='#475569', width=2)

    # Text in exact reading order
    c.add_text('Annual Operating Cost Bridge', 44, 22, style='arial_bold', px=20, colour='#0f172a', anchor='lt')
    c.add_text('Fiscal variance from 2025 baseline to 2026 forecast', 44, 52, style='arial', px=13,
               colour='#475569', anchor='lt')
    c.add_text('USD Millions', 36, (py0 + py1) / 2, style='arial_bold', px=15, colour='#1e293b',
               angle=90, anchor='mm')

    for val in y_ticks:
        c.add_text(str(val), px0 - 14, y_map(val), style='arial', px=13, colour='#334155', anchor='rm')

    c.add_text('One-time migration', 206, 152, style='segoe_bold', px=13, colour='#0f766e', angle=-16, anchor='mm')
    c.add_text('Q2 Audit', m1_x - 14, 344, style='segoe_bold', px=12, colour='#475569', angle=90, anchor='mm')
    c.add_text('Rate Cap', m2_x - 14, 344, style='segoe_bold', px=12, colour='#475569', angle=90, anchor='mm')

    for cx, ty, val_str, ink in bar_label_pos:
        c.add_text(val_str, cx, ty, style='arial_bold', px=13, colour=ink, anchor='mb')

    for cx, (label, *_) in zip(centers, steps, strict=True):
        c.add_text(label, cx - 8, py1 + 14, style='arial', px=13, colour='#1e293b', angle=-45, anchor='lt')

    c.add_text('Cost Component', (px0 + px1) / 2, 604, style='arial_bold', px=15, colour='#0f172a', anchor='mm')
    return c.to_case()


# Case 10: High-clutter dark multi-panel telemetry dashboard (+90, -90, +45, +20, 0 deg)

def _build_telemetry_clutter_hard() -> Case:
    c = ChartCanvas('telemetry_clutter_hard', 'chart_clutter', 1120, 680, '#0b1120')
    d = c.draw
    rng = random.Random(202610)

    # Header KPI chips (drawn as background rectangles)
    chips = ((692, 24, 814, 58, '#132a24', '#10b981'),
             (828, 24, 950, 58, '#1e293b', '#38bdf8'),
             (964, 24, 1086, 58, '#2c1722', '#f43f5e'))
    for x0, y0, x1, y1, fill, outline in chips:
        d.rounded_rectangle((x0, y0, x1, y1), radius=6, fill=fill, outline=outline, width=1)

    # Main plot area
    px0, py0, px1, py1 = 116, 126, 792, 510
    d.rectangle((px0, py0, px1, py1), fill='#111827', outline='#334155', width=1)

    # Hatched alert band (450 to 600 MB/s)
    alert_y = round(py1 - (450.0 / 600.0) * (py1 - py0))
    _hatched_rect(c.image, (px0 + 1, py0 + 1, px1 - 1, alert_y),
                  tint='#881337', alpha=0.22, stripe='#4c1d2e', spacing=11, width=1)

    # Dense minor + major gridlines
    for val in range(75, 600, 150):
        gy = round(py1 - (val / 600.0) * (py1 - py0))
        d.line((px0 + 1, gy, px1 - 1, gy), fill='#172030', width=1)
    left_ticks = (600, 450, 300, 150, 0)
    right_ticks = (64, 48, 32, 16, 0)
    for i, val in enumerate(left_ticks):
        gy = round(py0 + i * (py1 - py0) / (len(left_ticks) - 1))
        if 0 < i < len(left_ticks) - 1:
            d.line((px0 + 1, gy, px1 - 1, gy), fill='#243044', width=1)
        d.line((px0 - 5, gy, px0, gy), fill='#64748b', width=1)
        d.line((px1, gy, px1 + 5, gy), fill='#64748b', width=1)

    stamps = ('10:00', '10:15', '10:30', '10:45', '11:00', '11:15', '11:30')
    sxs = [round(px0 + (i + 0.5) * (px1 - px0) / len(stamps)) for i in range(len(stamps))]
    for gx in sxs:
        d.line((gx, py0 + 1, gx, py1 - 1), fill='#1f2937', width=1)
        d.line((gx, py1, gx, py1 + 5), fill='#64748b', width=1)

    # Vertical failover event marker
    failover_x = round(px0 + 0.67 * (px1 - px0))
    _dashed_line(d, failover_x, py0 + 2, failover_x, py1 - 2, '#f43f5e', width=2, dash=6, gap=4)

    # Dual telemetry series + error bars (high realistic clutter)
    n_pts = 43
    tp_pts, qd_pts = [], []
    for i in range(n_pts):
        t = i / (n_pts - 1)
        x = px0 + t * (px1 - px0)
        # Rising sustained burst across the first half, dip at failover, recovery
        tp = 155 + 275 * min(1.0, t / 0.56)
        if t > 0.64:
            tp = 230 + 165 * ((t - 0.64) / 0.36)
        tp += 22 * math.sin(t * 21.0) + rng.uniform(-16, 16)
        tp = max(70.0, min(555.0, tp))
        qd = 14 + 26 * math.exp(-((t - 0.66) / 0.09) ** 2) + 8 * math.sin(t * 14.0) + rng.uniform(-2.5, 2.5)
        qd = max(4.0, min(56.0, qd))
        tp_pts.append((x, py1 - (tp / 600.0) * (py1 - py0)))
        qd_pts.append((x, py1 - (qd / 64.0) * (py1 - py0)))

    # Error bars on sampled throughput points (clutter that must not trigger false OCR!)
    for i in range(2, n_pts - 1, 4):
        ex, ey = tp_pts[i]
        err = 14 + (i % 3) * 5
        d.line((ex, max(py0 + 4, ey - err), ex, min(py1 - 4, ey + err)), fill='#059669', width=1)
        d.line((ex - 4, max(py0 + 4, ey - err), ex + 4, max(py0 + 4, ey - err)), fill='#059669', width=1)
        d.line((ex - 4, min(py1 - 4, ey + err), ex + 4, min(py1 - 4, ey + err)), fill='#059669', width=1)

    d.line(tp_pts, fill='#34d399', width=2)
    d.line(qd_pts, fill='#a78bfa', width=2)
    for i in range(0, n_pts, 5):
        tx, ty = tp_pts[i]
        d.ellipse((tx - 3, ty - 3, tx + 3, ty + 3), fill='#34d399', outline='#0b1120')

    # Spines
    d.line((px0, py0, px0, py1), fill='#64748b', width=2)
    d.line((px1, py0, px1, py1), fill='#64748b', width=2)
    d.line((px0, py1, px1, py1), fill='#64748b', width=2)

    # Legend swatches below subtitle
    d.line((40, 96, 66, 96), fill='#34d399', width=3)
    d.line((184, 96, 210, 96), fill='#a78bfa', width=3)

    # Right-side Pool Share panel (non-text container + bars)
    rx0, ry0, rx1, ry1 = 886, 126, 1094, 510
    d.rounded_rectangle((rx0, ry0, rx1, ry1), radius=8, fill='#111827', outline='#334155', width=1)
    pools = (
        ('Storage', 41, '#34d399'),
        ('Network', 27, '#38bdf8'),
        ('Compute', 19, '#a78bfa'),
        ('Cache', 13, '#f59e0b'),
    )
    bar_track_w = (rx1 - rx0) - 32
    for i, (_, pct, col) in enumerate(pools):
        by = ry0 + 96 + i * 82
        d.rounded_rectangle((rx0 + 16, by, rx0 + 16 + bar_track_w, by + 14), radius=4, fill='#1e293b')
        fill_w = max(8, round(bar_track_w * pct / 50.0))
        d.rounded_rectangle((rx0 + 16, by, rx0 + 16 + fill_w, by + 14), radius=4, fill=col)

    # Text in exact reading order
    c.add_text('Cluster IO Telemetry', 38, 20, style='segoe_bold', px=20, colour='#f8fafc', anchor='lt')
    c.add_text('Live storage pipeline and queue pressure', 38, 50, style='segoe', px=13, colour='#94a3b8', anchor='lt')
    c.add_text('AVG 412.6', 753, 41, style='consola_bold', px=13, colour='#6ee7b7', anchor='mm')
    c.add_text('MAX 589.1', 889, 41, style='consola_bold', px=13, colour='#7dd3fc', anchor='mm')
    c.add_text('ERR 0.02%', 1025, 41, style='consola_bold', px=13, colour='#fda4af', anchor='mm')

    c.add_text('Throughput', 74, 96, style='segoe', px=13, colour='#cbd5e1', anchor='lm')
    c.add_text('Queue Depth', 218, 96, style='segoe', px=13, colour='#cbd5e1', anchor='lm')

    c.add_text('Throughput (MB/s)', 30, (py0 + py1) / 2, style='segoe_bold', px=14, colour='#34d399',
               angle=90, anchor='mm')
    for i, val in enumerate(left_ticks):
        gy = py0 + i * (py1 - py0) / (len(left_ticks) - 1)
        c.add_text(str(val), px0 - 12, gy, style='consola', px=12, colour='#94a3b8', anchor='rm')

    c.add_text('Sustained burst', 310, 260, style='segoe_bold', px=13, colour='#6ee7b7', angle=20, anchor='mm')
    c.add_text('Failover', failover_x - 16, 204, style='segoe_bold', px=13, colour='#fda4af', angle=90, anchor='mm')

    for i, val in enumerate(right_ticks):
        gy = py0 + i * (py1 - py0) / (len(right_ticks) - 1)
        c.add_text(str(val), px1 + 12, gy, style='consola', px=12, colour='#94a3b8', anchor='lm')
    c.add_text('Queue Depth', 856, (py0 + py1) / 2, style='segoe_bold', px=14, colour='#a78bfa',
               angle=-90, anchor='mm')

    for gx, stamp in zip(sxs, stamps, strict=True):
        c.add_text(stamp, gx + 4, py1 + 14, style='consola', px=12, colour='#cbd5e1', angle=45, anchor='rt')
    c.add_text('UTC Timestamp', (px0 + px1) / 2, 608, style='segoe_bold', px=14, colour='#e2e8f0', anchor='mm')

    c.add_text('Pool Share', rx0 + 16, ry0 + 24, style='segoe_bold', px=15, colour='#f1f5f9', anchor='lt')
    for i, (label, pct, _) in enumerate(pools):
        ty = ry0 + 74 + i * 82
        c.add_text(label, rx0 + 16, ty, style='segoe', px=13, colour='#e2e8f0', anchor='lm')
        c.add_text(f'{pct}%', rx1 - 16, ty, style='consola_bold', px=13, colour='#cbd5e1', anchor='rm')

    c.add_text('Node cluster-04 | 15s window | CRC verified', 38, 650, style='consola', px=12,
               colour='#94a3b8', anchor='lt')
    return c.to_case()


def cases():
    yield _build_line_axis_case(vertical_y_title=False)
    yield _build_line_axis_case(vertical_y_title=True)
    yield _build_dual_axis_vertical_dark()
    yield _build_bar_ticks_case(slanted_45=False)
    yield _build_bar_ticks_case(slanted_45=True)
    yield _build_bar_ticks_slanted_60_dark()
    yield _build_scatter_angled_case(diagonal=False)
    yield _build_scatter_angled_case(diagonal=True)
    yield _build_waterfall_mixed_angles()
    yield _build_telemetry_clutter_hard()
