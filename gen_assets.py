from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

# ====== 如需换名，只改这两行即可 ======
APP_TITLE = "3DSDrop"
APP_SUB   = "Transfer & CIA Installer"
ICON_TAG  = "DROP"   # 48x48 图标底部的短字（建议 3~4 个大写字母）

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
    tw, th = bb[2] - bb[0], bb[3] - bb[1]
    tx = x0 + (x1 - x0 - tw) // 2 - bb[0]
    ty = y0 + (y1 - y0 - th) // 2 - bb[1]
    draw.text((tx, ty), text, font=font, fill=fill)

def make_icon(out_path: str = "icon.png"):
    # 用 4x 超采样绘制再缩小到 48x48，边缘更锐利干净
    S = 4
    W, H = 48 * S, 48 * S
    img = Image.new("RGBA", (W, H), (16, 22, 34, 255))
    d = ImageDraw.Draw(img)

    # 外框与底板
    d.rounded_rectangle([2*S, 2*S, W-2*S-1, H-2*S-1], radius=9*S, fill=(22, 32, 52, 255), outline=(59, 130, 246, 255), width=2*S)
    # 顶部细亮条
    d.rounded_rectangle([12*S, 6*S, 36*S, 8*S], radius=1*S, fill=(96, 165, 250, 255))

    # 居中极简「投送箭头 + 托盘」图形
    # 箭杆
    d.rounded_rectangle([21*S, 11*S, 27*S, 22*S], radius=2*S, fill=(56, 189, 248, 255))
    # 箭头三角
    d.polygon([(15*S, 20*S), (33*S, 20*S), (24*S, 29*S)], fill=(56, 189, 248, 255))
    # 底部承接托盘（翡翠绿）
    d.rounded_rectangle([13*S, 29*S, 35*S, 32*S], radius=1*S, fill=(52, 211, 153, 255))

    # 底部短标题
    f = load_font(10 * S, bold=True)
    draw_centered_text(d, (4*S, 33*S, 44*S, 45*S), ICON_TAG, f, (240, 246, 255, 255))

    img = img.resize((48, 48), Image.Resampling.LANCZOS)
    img.save(out_path)
    print(f"已生成 {out_path} (48x48)")

def make_banner(out_path: str = "banner.png"):
    # 2x 超采样绘制再缩放到 256x128
    S = 2
    W, H = 256 * S, 128 * S
    img = Image.new("RGBA", (W, H), (14, 19, 30, 255))
    d = ImageDraw.Draw(img)

    # 主卡片底板与外框
    d.rounded_rectangle([4*S, 4*S, W-4*S-1, H-4*S-1], radius=10*S, fill=(20, 27, 42, 255), outline=(59, 130, 246, 255), width=2*S)
    # 顶部品牌色条
    d.rounded_rectangle([4*S, 4*S, W-4*S-1, 16*S], radius=10*S, fill=(37, 99, 235, 255))
    d.rectangle([4*S, 11*S, W-4*S-1, 16*S], fill=(37, 99, 235, 255))

    # 左侧小图标徽章
    bx, by = 18*S, 28*S
    d.rounded_rectangle([bx, by, bx+44*S, by+44*S], radius=9*S, fill=(26, 38, 62, 255), outline=(96, 165, 250, 255), width=2*S)
    d.rounded_rectangle([bx+19*S, by+9*S, bx+25*S, by+22*S], radius=2*S, fill=(56, 189, 248, 255))
    d.polygon([(bx+12*S, by+20*S), (bx+32*S, by+20*S), (bx+22*S, by+31*S)], fill=(56, 189, 248, 255))
    d.rounded_rectangle([bx+11*S, by+33*S, bx+33*S, by+36*S], radius=1*S, fill=(52, 211, 153, 255))

    # 右侧主标题 + 副标题
    f_title = load_font(24 * S, bold=True)
    f_sub   = load_font(11 * S, bold=False)
    d.text((74*S, 28*S), APP_TITLE, font=f_title, fill=(255, 255, 255, 255))
    d.text((75*S, 57*S), APP_SUB, font=f_sub, fill=(148, 163, 184, 255))

    # 底部 4 个模块色块胶囊（对应主界面四个入口）
    pills = [
        ("LocalSend", (37, 99, 235, 255)),
        ("Web",       (16, 135, 100, 255)),
        ("Local CIA", (124, 58, 237, 255)),
        ("Bridge",    (180, 83, 9, 255)),
    ]
    f_pill = load_font(9 * S, bold=True)
    px = 14 * S
    pw = 54 * S
    gap = 4 * S
    py0, py1 = 88 * S, 110 * S
    for label, color in pills:
        d.rounded_rectangle([px, py0, px + pw, py1], radius=5*S, fill=color)
        draw_centered_text(d, (px, py0, px + pw, py1), label, f_pill, (255, 255, 255, 255))
        px += pw + gap

    img = img.resize((256, 128), Image.Resampling.LANCZOS)
    img.save(out_path)
    print(f"已生成 {out_path} (256x128)")

if __name__ == "__main__":
    make_icon("icon.png")
    make_banner("banner.png")
