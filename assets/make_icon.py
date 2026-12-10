from PIL import Image, ImageDraw
import os

def make_icon(out_ico_path: str, preview_png_path: str):
    size = 1024
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)

    # 1. Rounded squircle dark badge
    pad = 44
    d.rounded_rectangle([pad, pad, size - pad, size - pad], radius=220,
                        fill=(12, 18, 32, 255), outline=(56, 189, 248, 235), width=22)

    # Soft translucent radial glow behind the ear using alpha_composite
    glow = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    gd = ImageDraw.Draw(glow)
    gd.ellipse([210, 140, 910, 840], fill=(30, 58, 108, 70))
    gd.ellipse([300, 220, 840, 760], fill=(56, 189, 248, 35))
    img = Image.alpha_composite(img, glow)
    d = ImageDraw.Draw(img)

    # 2. Cute stylized Ear on the right side
    d.ellipse([500, 180, 860, 680], fill=(253, 186, 116, 255), outline=(234, 88, 12, 255), width=16)
    d.ellipse([480, 520, 680, 800], fill=(253, 186, 116, 255), outline=(234, 88, 12, 255), width=16)
    d.ellipse([515, 220, 825, 670], fill=(253, 186, 116, 255))
    d.ellipse([495, 515, 665, 780], fill=(253, 186, 116, 255))

    # Inner ear shadow / canal fold
    d.arc([555, 255, 795, 600], start=210, end=75, fill=(194, 65, 12, 255), width=24)
    # Dark ear canal opening
    d.ellipse([485, 420, 655, 605], fill=(124, 45, 18, 255))
    d.ellipse([505, 445, 620, 575], fill=(67, 20, 7, 255))

    # 3. Funny glowing golden target inside the canal + tiny crosshair
    d.ellipse([545, 480, 605, 538], fill=(250, 204, 21, 255), outline=(234, 179, 8, 255), width=6)
    d.ellipse([558, 492, 576, 510], fill=(254, 249, 195, 255))

    # 4. Translucent spotlight cone from otoscope tip onto the canal
    beam = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    bd = ImageDraw.Draw(beam)
    bd.polygon([(405, 608), (575, 455), (602, 558)], fill=(56, 189, 248, 105))
    bd.polygon([(410, 606), (568, 478), (588, 540)], fill=(186, 230, 253, 80))
    img = Image.alpha_composite(img, beam)
    d = ImageDraw.Draw(img)

    # 5. Sleek Otoscope Wand coming from bottom-left
    d.line([(135, 845), (335, 675)], fill=(148, 163, 184, 255), width=68)
    d.ellipse([101, 811, 169, 879], fill=(100, 116, 139, 255))
    d.line([(245, 751), (295, 709)], fill=(56, 189, 248, 255), width=74)
    d.polygon([(315, 650), (360, 702), (430, 610), (402, 582)], fill=(226, 232, 240, 255))
    d.ellipse([388, 574, 442, 628], fill=(56, 189, 248, 255), outline=(224, 242, 254, 255), width=8)

    # 6. Funny red REC dot in top-left corner of badge
    d.ellipse([140, 145, 225, 230], fill=(239, 68, 68, 255), outline=(254, 202, 202, 230), width=10)

    os.makedirs(os.path.dirname(out_ico_path), exist_ok=True)
    img.save(preview_png_path)
    img.save(out_ico_path, format="ICO", sizes=[(256, 256), (64, 64), (48, 48), (32, 32), (16, 16)])
    print("Saved icon:", out_ico_path)

if __name__ == "__main__":
    make_icon(
        r"C:\Users\Attan\.gemini\antigravity\scratch\airlook-native\assets\waxcam.ico",
        r"C:\Users\Attan\.gemini\antigravity\scratch\airlook-native\assets\waxcam_preview.png",
    )
