# -*- coding: utf-8 -*-
"""生成托盘图标（键盘图形），浅色/深色两套，各含 16x16 与 32x32，输出 .ico"""
import os
import struct


def _in_round_rect(x, y, rx, ry, rw, rh, r):
    """判断点 (x,y) 是否在圆角矩形内"""
    if x < rx or x >= rx + rw or y < ry or y >= ry + rh:
        return False
    cx = min(max(x, rx + r), rx + rw - 1 - r)
    cy = min(max(y, ry + r), ry + rh - 1 - r)
    dx = x - cx
    dy = y - cy
    return dx * dx + dy * dy <= r * r


def _pixel(size, x, y, body, keys):
    """返回 (r, g, b, a)，与 Qt 绘制的键盘图标一致"""
    if size == 32:
        if _in_round_rect(x, y, 3, 9, 26, 17, 3):
            for row in range(2):
                for col in range(8):
                    kx = 5 + col * 3
                    ky = 11 + row * 4
                    if _in_round_rect(x, y, kx, ky, 2, 2, 1):
                        return keys + (255,)
            if _in_round_rect(x, y, 10, 19, 12, 3, 1):
                return keys + (255,)
            return body + (255,)
    elif size == 16:
        if _in_round_rect(x, y, 1, 4, 14, 10, 2):
            for row in range(2):
                for col in range(6):
                    kx = 3 + col * 2
                    ky = 6 + row * 3
                    if _in_round_rect(x, y, kx, ky, 1, 1, 0):
                        return keys + (255,)
            if _in_round_rect(x, y, 5, 10, 6, 2, 0):
                return keys + (255,)
            return body + (255,)
    return (0, 0, 0, 0)


def _render(size, body, keys):
    """渲染 32bpp 图标数据：XOR(BGRA, 自底向上) + AND(全 0)"""
    xor = bytearray()
    for y in range(size - 1, -1, -1):
        for x in range(size):
            r, g, b, a = _pixel(size, x, y, body, keys)
            xor += bytes((b, g, r, a))
    and_mask = bytearray(size * size // 8)
    return bytes(xor), bytes(and_mask)


def _write_ico(path, images):
    """images: list of (size, xor, and)"""
    n = len(images)
    header = struct.pack("<HHH", 0, 1, n)
    entries = b""
    offset = 6 + 16 * n
    payload = b""
    for size, xor, and_mask in images:
        bh = 40 + len(xor) + len(and_mask)
        entries += struct.pack(
            "<BBBBHHII", size, size, 0, 0, 1, 32, bh, offset)
        bih = struct.pack(
            "<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0, len(xor), 0, 0, 0, 0)
        payload += bih + xor + and_mask
        offset += bh
    with open(path, "wb") as f:
        f.write(header + entries + payload)


def main():
    out_dir = os.path.dirname(os.path.abspath(__file__))
    # 浅色主题: 深色键盘 + 浅色键帽
    light = [(16,) + _render(16, (70, 70, 70), (225, 225, 225)),
             (32,) + _render(32, (70, 70, 70), (225, 225, 225))]
    # 深色主题: 浅色键盘 + 深色键帽
    dark = [(16,) + _render(16, (220, 220, 220), (50, 50, 50)),
            (32,) + _render(32, (220, 220, 220), (50, 50, 50))]
    _write_ico(os.path.join(out_dir, "icon_light.ico"), light)
    _write_ico(os.path.join(out_dir, "icon_dark.ico"), dark)
    print("icon_light.ico / icon_dark.ico generated")


if __name__ == "__main__":
    main()
