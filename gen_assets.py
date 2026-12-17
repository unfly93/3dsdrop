from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

APP_TITLE = "3DSDrop"
APP_SUB   = "Transfer & CIA Installer"

def load_font(size: int, bold: bool = True):
    candidates = [
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf" if bold else "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
    ]
    for p in candidates:
        if Path(p).exists():
            return ImageFont.truetype(p, size)
    return ImageFont.load_default()

def draw_centered_text(draw, box, text, font, fill):
    x0, y0, x1, y1 = box
    bb = draw.textbbox((0, 0), text, font=font)
    ref = draw.textbbox((0, 0), "Ag", font=font)
    tw = bb[2] - bb[0]
    th = ref[3] - ref[1]
    tx = x0 + (x1 - x0 - tw) // 2 - bb[0]
    ty = y0 + (y1 - y0 - th) // 2 - ref[1]
    draw.text((tx, ty), text, font=font, fill=fill)

def draw_badge(d, bx: int, by: int, size: int):
    """在 (bx, by) 处绘制 size x size 的同款图标徽章（icon.png 与 banner.png 共用）"""
    u = size / 44.0
    d.rounded_rectangle(
        [bx, by, bx + size, by + size],
        radius=int(round(9 * u)),
        fill=(26, 38, 62, 255),
        outline=(96, 165, 250, 255),
        width=max(2, int(round(2 * u))),
    )
    # 箭杆
    d.rounded_rectangle(
        [bx + int(round(19 * u)), by + int(round(9 * u)), bx + int(round(25 * u)), by + int(round(22 * u))],
        radius=max(1, int(round(2 * u))),
        fill=(56, 189, 248, 255),
    )
    # 箭头三角
    d.polygon(
        [
            (bx + int(round(12 * u)), by + int(round(20 * u))),
            (bx + int(round(32 * u)), by + int(round(20 * u))),
            (bx + int(round(22 * u)), by + int(round(31 * u))),
        ],
        fill=(56, 189, 248, 255),
    )
    # 底部托盘
    d.rounded_rectangle(
        [bx + int(round(11 * u)), by + int(round(33 * u)), bx + int(round(33 * u)), by + int(round(36 * u))],
        radius=max(1, int(round(1.5 * u))),
        fill=(52, 211, 153, 255),
    )

def make_icon(out_path: str = "icon.png"):
    # 4x 超采样绘制 48x48，与 banner 中的徽章完全一致
    S = 4
    W, H = 48 * S, 48 * S
    img = Image.new("RGBA", (W, H), (14, 19, 30, 255))
    d = ImageDraw.Draw(img)
    pad = 2 * S
    draw_badge(d, pad, pad, W - pad * 2 - 1)
    img = img.resize((48, 48), Image.Resampling.LANCZOS)
    img.save(out_path)
    print(f"已生成 {out_path} (48x48)")

def make_banner(out_path: str = "banner.png"):
    S = 2
    W, H = 256 * S, 128 * S
    card_box = [4*S, 4*S, W-4*S-1, H-4*S-1]
    radius = 10 * S
    cap_h = 10 * S

    card = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    dc = ImageDraw.Draw(card)
    dc.rectangle(card_box, fill=(20, 27, 42, 255))

    top_cap_y1 = 4 * S + cap_h
    bot_cap_y0 = H - 4 * S - cap_h

    # 1. 上下对称封边
    cap_color = (29, 78, 216, 255)
    dc.rectangle([4*S, 4*S, W-4*S-1, top_cap_y1], fill=cap_color)
    dc.rectangle([4*S, bot_cap_y0, W-4*S-1, H-4*S-1], fill=cap_color)

    # 2. 中间黑色主区：徽章 + 文字整体水平和垂直居中
    pills_h = 28 * S
    pills_y1 = bot_cap_y0
    pills_y0 = pills_y1 - pills_h

    f_title = load_font(24 * S, bold=True)
    f_sub   = load_font(11 * S, bold=False)
    tb = dc.textbbox((0, 0), APP_TITLE, font=f_title)
    sb = dc.textbbox((0, 0), APP_SUB, font=f_sub)
    text_w = max(tb[2] - tb[0], sb[2] - sb[0])

    badge_sz = 44 * S
    gap = 12 * S
    total_w = badge_sz + gap + text_w
    bx = (W - total_w) // 2
    mid_cy = (top_cap_y1 + pills_y0) // 2
    by = mid_cy - badge_sz // 2

    draw_badge(dc, bx, by, badge_sz)
    tx = bx + badge_sz + gap
    dc.text((tx - tb[0], by - 1*S), APP_TITLE, font=f_title, fill=(255, 255, 255, 255))
    dc.text((tx - sb[0], by + 28*S), APP_SUB, font=f_sub, fill=(148, 163, 184, 255))

    # 3. 底部四个平直色块
    pills = [
        ("LocalSend", (59, 130, 246, 255)),
        ("Web",       (16, 135, 100, 255)),
        ("Local CIA", (124, 58, 237, 255)),
        ("Bridge",    (180, 83, 9, 255)),
    ]
    inner_x0 = 6 * S
    inner_x1 = W - 6 * S
    pw = (inner_x1 - inner_x0) // 4

    f_pill = load_font(10 * S, bold=True)
    for sz in range(11 * S, 7 * S, -1):
        cand = load_font(sz, bold=True)
        max_w = max(dc.textbbox((0, 0), lbl, font=cand)[2] - dc.textbbox((0, 0), lbl, font=cand)[0] for lbl, _ in pills)
        if max_w <= pw - 6 * S:
            f_pill = cand
            break

    for i, (label, color) in enumerate(pills):
        x0 = inner_x0 + i * pw
        x1 = inner_x1 if i == 3 else (x0 + pw)
        rx0 = 4 * S if i == 0 else x0
        rx1 = W - 4 * S if i == 3 else x1
        dc.rectangle([rx0, pills_y0, rx1, pills_y1], fill=color)
        draw_centered_text(dc, (x0, pills_y0, x1, pills_y1), label, f_pill, (255, 255, 255, 255))

    mask = Image.new("L", (W, H), 0)
    ImageDraw.Draw(mask).rounded_rectangle(card_box, radius=radius, fill=255)
    img = Image.new("RGBA", (W, H), (14, 19, 30, 255))
    img.paste(card, (0, 0), mask)
    ImageDraw.Draw(img).rounded_rectangle(card_box, radius=radius, outline=(59, 130, 246, 255), width=2*S)

    img = img.resize((256, 128), Image.Resampling.LANCZOS)
    img.save(out_path)
    print(f"已生成 {out_path} (256x128)")

if __name__ == "__main__":
    make_icon("icon.png")
    make_banner("banner.png")
