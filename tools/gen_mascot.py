import json
import math
import os
import struct
import zlib


def png_chunk(chunk_type, data):
    chunk = chunk_type + data
    return struct.pack(">I", len(data)) + chunk + struct.pack(">I", zlib.crc32(chunk) & 0xFFFFFFFF)


def paeth_predictor(a, b, c):
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def filter_png_row(row, prev, bpp, filter_type):
    n = len(row)
    out = bytearray(n + 1)
    out[0] = filter_type
    if filter_type == 0:
        out[1:] = row
    elif filter_type == 1:
        for i in range(n):
            a = row[i - bpp] if i >= bpp else 0
            out[i + 1] = (row[i] - a) & 0xFF
    elif filter_type == 2:
        for i in range(n):
            b = prev[i] if prev is not None else 0
            out[i + 1] = (row[i] - b) & 0xFF
    elif filter_type == 3:
        for i in range(n):
            a = row[i - bpp] if i >= bpp else 0
            b = prev[i] if prev is not None else 0
            out[i + 1] = (row[i] - ((a + b) >> 1)) & 0xFF
    elif filter_type == 4:
        for i in range(n):
            a = row[i - bpp] if i >= bpp else 0
            b = prev[i] if prev is not None else 0
            c = prev[i - bpp] if (prev is not None and i >= bpp) else 0
            out[i + 1] = (row[i] - paeth_predictor(a, b, c)) & 0xFF
    return bytes(out)


def compress_png_idat(raw_bytes):
    best = zlib.compress(raw_bytes, 9)
    for strategy in (zlib.Z_DEFAULT_STRATEGY, zlib.Z_FILTERED, zlib.Z_RLE):
        for mem_level in (8, 9):
            compressor = zlib.compressobj(9, zlib.DEFLATED, 15, mem_level, strategy)
            candidate = compressor.compress(raw_bytes) + compressor.flush()
            if len(candidate) < len(best):
                best = candidate
    return best


def build_png_from_pixels(width, height, pixels, bpp, color_type, extra_chunks=b""):
    stride = width * bpp
    ihdr = struct.pack(">IIBBBBB", width, height, 8, color_type, 0, 0, 0)
    header = b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", ihdr) + extra_chunks
    iend = png_chunk(b"IEND", b"")
    best_png = None
    for mode in (0, 1, 2, 3, 4, "adaptive"):
        raw = bytearray()
        prev = None
        for y in range(height):
            row = pixels[y * stride : (y + 1) * stride]
            if mode == "adaptive":
                best_row = None
                best_score = 1 << 60
                for ft in range(5):
                    cand = filter_png_row(row, prev, bpp, ft)
                    score = sum(x if x < 128 else 256 - x for x in cand[1:])
                    if score < best_score:
                        best_score = score
                        best_row = cand
                raw.extend(best_row)
            else:
                raw.extend(filter_png_row(row, prev, bpp, mode))
            prev = row
        candidate = header + png_chunk(b"IDAT", compress_png_idat(bytes(raw))) + iend
        if best_png is None or len(candidate) < len(best_png):
            best_png = candidate
    return best_png


def encode_png_rgba(width, height, rgba_bytes):
    pixel_count = width * height
    opaque = all(rgba_bytes[i] == 255 for i in range(3, len(rgba_bytes), 4))
    if not opaque:
        return build_png_from_pixels(width, height, rgba_bytes, 4, 6)

    rgb = bytearray(pixel_count * 3)
    rgb[0::3] = rgba_bytes[0::4]
    rgb[1::3] = rgba_bytes[1::4]
    rgb[2::3] = rgba_bytes[2::4]
    rgb_bytes = bytes(rgb)
    best_png = build_png_from_pixels(width, height, rgb_bytes, 3, 2)

    palette_map = {}
    palette = bytearray()
    indices = bytearray(pixel_count)
    fits_palette = True
    for i in range(pixel_count):
        color = rgb_bytes[i * 3 : i * 3 + 3]
        idx = palette_map.get(color)
        if idx is None:
            if len(palette_map) >= 256:
                fits_palette = False
                break
            idx = len(palette_map)
            palette_map[color] = idx
            palette.extend(color)
        indices[i] = idx

    if fits_palette:
        plte_chunk = png_chunk(b"PLTE", bytes(palette))
        pal_png = build_png_from_pixels(width, height, bytes(indices), 1, 3, plte_chunk)
        if len(pal_png) < len(best_png):
            best_png = pal_png

    return best_png


def clamp01(x):
    if x < 0.0:
        return 0.0
    if x > 1.0:
        return 1.0
    return x


def smoothstep(edge0, edge1, x):
    t = clamp01((x - edge0) / (edge1 - edge0))
    return t * t * (3.0 - 2.0 * t)


def lerp(a, b, t):
    return a + (b - a) * t


def blend_rgb(dst, src, alpha):
    return (
        lerp(dst[0], src[0], alpha),
        lerp(dst[1], src[1], alpha),
        lerp(dst[2], src[2], alpha),
    )


def make_face_texture(size=512):
    buf = bytearray(size * size * 4)
    skin = (0.98, 0.87, 0.76)
    cheek_col = (0.95, 0.56, 0.54)
    eye_col = (0.11, 0.10, 0.14)
    iris_col = (0.24, 0.34, 0.52)
    brow_col = (0.28, 0.20, 0.16)
    mouth_col = (0.48, 0.21, 0.20)
    white = (1.0, 1.0, 1.0)
    hair_col = (0.26, 0.18, 0.14)
    band_col = (0.94, 0.79, 0.65)

    for py in range(size):
        v = (py + 0.5) / size
        for px in range(size):
            u = (px + 0.5) / size
            col = skin

            hair_wave = 0.29 + 0.03 * math.sin((u - 0.5) * 18.0)
            if abs(u - 0.5) > 0.24:
                back_blend = smoothstep(0.24, 0.32, abs(u - 0.5))
                hair_wave = lerp(hair_wave, 0.64, back_blend)
            hair_mask = 1.0 - smoothstep(hair_wave - 0.012, hair_wave + 0.012, v)
            col = blend_rgb(col, hair_col, hair_mask)

            neck_shade = smoothstep(0.80, 0.96, v)
            col = blend_rgb(col, band_col, neck_shade * 0.55)

            for sx in (-1.0, 1.0):
                cx = 0.5 + sx * 0.088
                cy = 0.610
                dx = (u - cx) / 0.030
                dy = (v - cy) / 0.034
                cd = math.sqrt(dx * dx + dy * dy)
                cheek_a = (1.0 - smoothstep(0.25, 1.0, cd)) * 0.68
                col = blend_rgb(col, cheek_col, cheek_a)

                ex = 0.5 + sx * 0.062
                ey = 0.515
                edx = (u - ex) / 0.019
                edy = (v - ey) / 0.052
                ed = math.sqrt(edx * edx + edy * edy)
                eye_a = 1.0 - smoothstep(0.88, 1.02, ed)
                col = blend_rgb(col, eye_col, eye_a)

                idx = (u - ex) / 0.013
                idy = (v - (ey + 0.016)) / 0.028
                idist = math.sqrt(idx * idx + idy * idy)
                iris_a = (1.0 - smoothstep(0.70, 1.0, idist)) * eye_a
                col = blend_rgb(col, iris_col, iris_a * 0.65)

                hx = ex - 0.0055
                hy = ey - 0.016
                hd = math.sqrt(((u - hx) / 0.006) ** 2 + ((v - hy) / 0.014) ** 2)
                hi_a = 1.0 - smoothstep(0.75, 1.05, hd)
                col = blend_rgb(col, white, hi_a)

                hx2 = ex + 0.0055
                hy2 = ey + 0.014
                hd2 = math.sqrt(((u - hx2) / 0.0032) ** 2 + ((v - hy2) / 0.0075) ** 2)
                hi2_a = 1.0 - smoothstep(0.75, 1.05, hd2)
                col = blend_rgb(col, white, hi2_a * 0.85)

                bx = 0.5 + sx * 0.062
                by = 0.428 + 0.010 * ((u - bx) / 0.024) ** 2
                bdx = abs(u - bx)
                bdy = abs(v - by)
                if bdx < 0.025:
                    brow_a = (1.0 - smoothstep(0.005, 0.010, bdy)) * (
                        1.0 - smoothstep(0.017, 0.025, bdx)
                    )
                    col = blend_rgb(col, brow_col, brow_a)

            mx = u - 0.5
            if abs(mx) < 0.034:
                my_curve = 0.625 - 18.0 * (mx * mx)
                md = abs(v - my_curve)
                mouth_a = (1.0 - smoothstep(0.005, 0.010, md)) * (
                    1.0 - smoothstep(0.022, 0.034, abs(mx))
                )
                col = blend_rgb(col, mouth_col, mouth_a)

            idx_px = (py * size + px) * 4
            buf[idx_px] = int(round(clamp01(col[0]) * 255.0))
            buf[idx_px + 1] = int(round(clamp01(col[1]) * 255.0))
            buf[idx_px + 2] = int(round(clamp01(col[2]) * 255.0))
            buf[idx_px + 3] = 255
    return encode_png_rgba(size, size, buf)


def make_beanie_texture(size=256):
    buf = bytearray(size * size * 4)
    base = (0.94, 0.42, 0.24)
    stripe = (0.99, 0.85, 0.34)
    accent = (0.18, 0.66, 0.64)
    dark = (0.76, 0.28, 0.16)

    for py in range(size):
        v = (py + 0.5) / size
        for px in range(size):
            u = (px + 0.5) / size
            rib = 0.5 + 0.5 * math.sin(u * 2.0 * math.pi * 24.0)
            col = blend_rgb(dark, base, 0.65 + 0.35 * rib)

            s1 = smoothstep(0.50, 0.53, v) * (1.0 - smoothstep(0.66, 0.69, v))
            col = blend_rgb(col, stripe, s1)

            s2 = smoothstep(0.69, 0.72, v) * (1.0 - smoothstep(0.81, 0.84, v))
            col = blend_rgb(col, accent, s2)

            if v > 0.85:
                brim_rib = 0.5 + 0.5 * math.sin(u * 2.0 * math.pi * 32.0)
                col = blend_rgb((0.14, 0.52, 0.52), accent, 0.55 + 0.45 * brim_rib)

            idx_px = (py * size + px) * 4
            buf[idx_px] = int(round(clamp01(col[0]) * 255.0))
            buf[idx_px + 1] = int(round(clamp01(col[1]) * 255.0))
            buf[idx_px + 2] = int(round(clamp01(col[2]) * 255.0))
            buf[idx_px + 3] = 255
    return encode_png_rgba(size, size, buf)


def make_hoodie_texture(size=256):
    buf = bytearray(size * size * 4)
    teal = (0.20, 0.68, 0.66)
    cream = (0.97, 0.94, 0.86)
    coral = (0.94, 0.43, 0.27)
    gold = (0.99, 0.82, 0.26)
    navy = (0.16, 0.25, 0.38)

    for py in range(size):
        v = (py + 0.5) / size
        for px in range(size):
            u = (px + 0.5) / size
            col = teal

            chest_band = smoothstep(0.32, 0.35, v) * (1.0 - smoothstep(0.58, 0.61, v))
            col = blend_rgb(col, cream, chest_band)

            trim_top = smoothstep(0.28, 0.30, v) * (1.0 - smoothstep(0.32, 0.34, v))
            trim_bot = smoothstep(0.58, 0.60, v) * (1.0 - smoothstep(0.62, 0.64, v))
            col = blend_rgb(col, coral, max(trim_top, trim_bot))

            hem = smoothstep(0.84, 0.87, v)
            col = blend_rgb(col, navy, hem)

            dx = (u - 0.5) * 2.0
            dy = v - 0.46
            r = math.sqrt(dx * dx + dy * dy)
            ang = math.atan2(dy, dx)
            star_r = 0.056 + 0.024 * math.cos(5.0 * (ang + math.pi * 0.5))
            star_a = 1.0 - smoothstep(star_r - 0.005, star_r + 0.005, r)
            col = blend_rgb(col, gold, star_a)

            ring_a = smoothstep(0.088, 0.095, r) * (1.0 - smoothstep(0.104, 0.111, r))
            col = blend_rgb(col, coral, ring_a)

            pocket_x = abs(u - 0.5)
            if pocket_x < 0.12 and 0.66 < v < 0.81:
                px_a = 1.0 - smoothstep(0.105, 0.12, pocket_x)
                py_a = smoothstep(0.66, 0.68, v) * (1.0 - smoothstep(0.79, 0.81, v))
                col = blend_rgb(col, navy, px_a * py_a * 0.45)

            idx_px = (py * size + px) * 4
            buf[idx_px] = int(round(clamp01(col[0]) * 255.0))
            buf[idx_px + 1] = int(round(clamp01(col[1]) * 255.0))
            buf[idx_px + 2] = int(round(clamp01(col[2]) * 255.0))
            buf[idx_px + 3] = 255
    return encode_png_rgba(size, size, buf)


def vec_norm(x, y, z):
    d = math.sqrt(x * x + y * y + z * z)
    if d < 1e-12:
        return (0.0, 1.0, 0.0)
    return (x / d, y / d, z / d)


def verify_ccw(positions, normals, indices):
    fixed = list(indices)
    for t in range(0, len(fixed), 3):
        i0, i1, i2 = fixed[t], fixed[t + 1], fixed[t + 2]
        p0 = positions[i0]
        p1 = positions[i1]
        p2 = positions[i2]
        e1 = (p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2])
        e2 = (p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2])
        cx = e1[1] * e2[2] - e1[2] * e2[1]
        cy = e1[2] * e2[0] - e1[0] * e2[2]
        cz = e1[0] * e2[1] - e1[1] * e2[0]
        n0 = normals[i0]
        n1 = normals[i1]
        n2 = normals[i2]
        nx = n0[0] + n1[0] + n2[0]
        ny = n0[1] + n1[1] + n2[1]
        nz = n0[2] + n1[2] + n2[2]
        if cx * nx + cy * ny + cz * nz < 0.0:
            fixed[t + 1], fixed[t + 2] = fixed[t + 2], fixed[t + 1]
    return fixed


def build_ellipsoid(rx, ry, rz, rings=28, segs=40, v_start=0.0, v_end=1.0, front_u_center=True):
    positions = []
    normals = []
    uvs = []
    indices = []

    for r in range(rings + 1):
        tv = r / rings
        theta = (0.002 + 0.996 * lerp(v_start, v_end, tv)) * math.pi
        st = math.sin(theta)
        ct = math.cos(theta)
        for s in range(segs + 1):
            tu = s / segs
            if front_u_center:
                phi = (tu - 0.5) * 2.0 * math.pi
                sx = math.sin(phi)
                cz = math.cos(phi)
                ux = st * sx
                uy = ct
                uz = st * cz
            else:
                phi = tu * 2.0 * math.pi
                ux = st * math.sin(phi)
                uy = ct
                uz = st * math.cos(phi)
            px = ux * rx
            py = uy * ry
            pz = uz * rz
            nx, ny, nz = vec_norm(ux / rx, uy / ry, uz / rz)
            positions.append((px, py, pz))
            normals.append((nx, ny, nz))
            uvs.append((tu, tv))

    row = segs + 1
    for r in range(rings):
        for s in range(segs):
            a = r * row + s
            b = a + 1
            c = a + row
            d = c + 1
            indices.extend([a, c, b, b, c, d])

    return positions, normals, uvs, verify_ccw(positions, normals, indices)


def build_torus(major_r, minor_r, segs=40, sides=20):
    positions = []
    normals = []
    uvs = []
    indices = []

    for i in range(segs + 1):
        u = i / segs
        phi = u * 2.0 * math.pi
        cp = math.cos(phi)
        sp = math.sin(phi)
        for j in range(sides + 1):
            v = j / sides
            theta = v * 2.0 * math.pi
            ct = math.cos(theta)
            st = math.sin(theta)
            rad = major_r + minor_r * ct
            px = rad * sp
            py = minor_r * st
            pz = rad * cp
            nx = ct * sp
            ny = st
            nz = ct * cp
            positions.append((px, py, pz))
            normals.append(vec_norm(nx, ny, nz))
            uvs.append((u, 0.88 + 0.10 * v))

    row = sides + 1
    for i in range(segs):
        for j in range(sides):
            a = i * row + j
            b = a + 1
            c = a + row
            d = c + 1
            indices.extend([a, c, b, b, c, d])

    return positions, normals, uvs, verify_ccw(positions, normals, indices)


def build_pear_torso(rings=28, segs=40):
    positions = []
    normals = []
    uvs = []
    indices = []

    profile_h = 0.56
    for r in range(rings + 1):
        tv = r / rings
        theta = (0.004 + 0.992 * tv) * math.pi
        st = math.sin(theta)
        ct = math.cos(theta)
        taper = 0.78 + 0.30 * smoothstep(0.0, 1.0, tv)
        rx = 0.34 * taper
        rz = 0.31 * taper
        ry = profile_h * 0.5

        eps = 0.002
        tv_p = clamp01(tv + eps)
        tv_m = clamp01(tv - eps)
        th_p = (0.004 + 0.992 * tv_p) * math.pi
        th_m = (0.004 + 0.992 * tv_m) * math.pi
        tap_p = 0.78 + 0.30 * smoothstep(0.0, 1.0, tv_p)
        tap_m = 0.78 + 0.30 * smoothstep(0.0, 1.0, tv_m)

        for s in range(segs + 1):
            tu = s / segs
            phi = (tu - 0.5) * 2.0 * math.pi
            sp = math.sin(phi)
            cp = math.cos(phi)

            px = st * sp * rx
            py = ct * ry
            pz = st * cp * rz

            dr_p = math.sin(th_p) * 0.34 * tap_p
            dr_m = math.sin(th_m) * 0.34 * tap_m
            dy_p = math.cos(th_p) * ry
            dy_m = math.cos(th_m) * ry
            tx_v = (dr_p - dr_m) * sp
            ty_v = dy_p - dy_m
            tz_v = (math.sin(th_p) * 0.31 * tap_p - math.sin(th_m) * 0.31 * tap_m) * cp

            tx_u = st * cp * rx
            ty_u = 0.0
            tz_u = -st * sp * rz

            nx = ty_u * tz_v - tz_u * ty_v
            ny = tz_u * tx_v - tx_u * tz_v
            nz = tx_u * ty_v - ty_u * tx_v
            if r == 0:
                nx, ny, nz = (0.0, 1.0, 0.0)
            elif r == rings:
                nx, ny, nz = (0.0, -1.0, 0.0)
            else:
                if nx * px + ny * py + nz * pz < 0.0:
                    nx, ny, nz = (-nx, -ny, -nz)
                nx, ny, nz = vec_norm(nx, ny, nz)

            positions.append((px, py, pz))
            normals.append((nx, ny, nz))
            uvs.append((tu, tv))

    row = segs + 1
    for r in range(rings):
        for s in range(segs):
            a = r * row + s
            b = a + 1
            c = a + row
            d = c + 1
            indices.extend([a, c, b, b, c, d])

    return positions, normals, uvs, verify_ccw(positions, normals, indices)


def build_capsule(radius, half_height, rings=10, segs=28):
    positions = []
    normals = []
    uvs = []
    indices = []

    profile = []
    for i in range(rings + 1):
        t = i / rings
        ang = (0.004 + 0.996 * t) * (math.pi * 0.5)
        r = radius * math.sin(ang)
        y = half_height + radius * math.cos(ang)
        nr = math.sin(ang)
        ny = math.cos(ang)
        profile.append((r, y, nr, ny, t * 0.35))
    for i in range(1, 5):
        t = i / 5
        y = lerp(half_height, -half_height, t)
        profile.append((radius, y, 1.0, 0.0, 0.35 + t * 0.30))
    for i in range(rings + 1):
        t = i / rings
        ang = (0.004 + 0.992 * t) * (math.pi * 0.5)
        r = radius * math.cos(ang)
        y = -half_height - radius * math.sin(ang)
        nr = math.cos(ang)
        ny = -math.sin(ang)
        profile.append((r, y, nr, ny, 0.65 + t * 0.35))

    for r_val, y_val, nr, ny, tv in profile:
        for s in range(segs + 1):
            tu = s / segs
            phi = (tu - 0.5) * 2.0 * math.pi
            sp = math.sin(phi)
            cp = math.cos(phi)
            positions.append((r_val * sp, y_val, r_val * cp))
            normals.append(vec_norm(nr * sp, ny, nr * cp))
            uvs.append((tu, tv))

    row = segs + 1
    for r in range(len(profile) - 1):
        for s in range(segs):
            a = r * row + s
            b = a + 1
            c = a + row
            d = c + 1
            indices.extend([a, c, b, b, c, d])

    return positions, normals, uvs, verify_ccw(positions, normals, indices)


def build_headband_arc(arc_rx, arc_ry, tube_r, arc_segs=28, sides=16):
    positions = []
    normals = []
    uvs = []
    indices = []

    start_ang = -0.52 * math.pi
    end_ang = 0.52 * math.pi

    for i in range(arc_segs + 1):
        u = i / arc_segs
        ang = lerp(start_ang, end_ang, u)
        cx = arc_rx * math.sin(ang)
        cy = arc_ry * math.cos(ang)
        tx = arc_rx * math.cos(ang)
        ty = -arc_ry * math.sin(ang)
        tlen = math.sqrt(tx * tx + ty * ty)
        tx /= tlen
        ty /= tlen
        out_x = -ty
        out_y = tx
        for j in range(sides + 1):
            v = j / sides
            theta = v * 2.0 * math.pi
            ct = math.cos(theta)
            st = math.sin(theta)
            nx = out_x * ct
            ny = out_y * ct
            nz = st
            px = cx + tube_r * nx
            py = cy + tube_r * ny
            pz = tube_r * nz
            positions.append((px, py, pz))
            normals.append(vec_norm(nx, ny, nz))
            uvs.append((u, v))

    row = sides + 1
    for i in range(arc_segs):
        for j in range(sides):
            a = i * row + j
            b = a + 1
            c = a + row
            d = c + 1
            indices.extend([a, c, b, b, c, d])

    return positions, normals, uvs, verify_ccw(positions, normals, indices)


def build_boot():
    positions = []
    normals = []
    uvs = []
    indices = []

    rx = 0.145
    ry = 0.115
    rz = 0.205
    rings = 20
    segs = 28

    for r in range(rings + 1):
        tv = r / rings
        theta = (0.004 + 0.992 * tv) * math.pi
        st = math.sin(theta)
        ct = math.cos(theta)
        for s in range(segs + 1):
            tu = s / segs
            phi = (tu - 0.5) * 2.0 * math.pi
            sp = math.sin(phi)
            cp = math.cos(phi)
            ux = st * sp
            uy = ct
            uz = st * cp

            px = ux * rx
            py = uy * ry
            pz = uz * rz
            if py < -0.055:
                py = -0.055 + (py + 0.055) * 0.25
            py += 0.070

            nx, ny, nz = vec_norm(ux / rx, uy / ry, uz / rz)
            if ct < -0.7:
                nx, ny, nz = vec_norm(nx * 0.3, -1.0, nz * 0.3)

            positions.append((px, py, pz))
            normals.append((nx, ny, nz))
            uvs.append((tu, tv))

    min_y = min(p[1] for p in positions)
    positions = [(p[0], p[1] - min_y, p[2]) for p in positions]

    row = segs + 1
    for r in range(rings):
        for s in range(segs):
            a = r * row + s
            b = a + 1
            c = a + row
            d = c + 1
            indices.extend([a, c, b, b, c, d])

    return positions, normals, uvs, verify_ccw(positions, normals, indices)


def merge_parts(parts):
    positions = []
    normals = []
    uvs = []
    indices = []
    for p_pos, p_norm, p_uv, p_idx, offset, rot_euler in parts:
        base = len(positions)
        cx, sx = math.cos(rot_euler[0]), math.sin(rot_euler[0])
        cy, sy = math.cos(rot_euler[1]), math.sin(rot_euler[1])
        cz, sz = math.cos(rot_euler[2]), math.sin(rot_euler[2])

        def xform(v, is_dir):
            x, y, z = v
            y1 = y * cx - z * sx
            z1 = y * sx + z * cx
            x1 = x
            x2 = x1 * cy + z1 * sy
            z2 = -x1 * sy + z1 * cy
            y2 = y1
            x3 = x2 * cz - y2 * sz
            y3 = x2 * sz + y2 * cz
            z3 = z2
            if is_dir:
                return vec_norm(x3, y3, z3)
            return (x3 + offset[0], y3 + offset[1], z3 + offset[2])

        for p in p_pos:
            positions.append(xform(p, False))
        for n in p_norm:
            normals.append(xform(n, True))
        uvs.extend(p_uv)
        for idx in p_idx:
            indices.append(base + idx)
    return positions, normals, uvs, indices


def quat_from_euler(rx, ry, rz):
    hx, hy, hz = rx * 0.5, ry * 0.5, rz * 0.5
    cx, sx = math.cos(hx), math.sin(hx)
    cy, sy = math.cos(hy), math.sin(hy)
    cz, sz = math.cos(hz), math.sin(hz)
    qw = cx * cy * cz + sx * sy * sz
    qx = sx * cy * cz - cx * sy * sz
    qy = cx * sy * cz + sx * cy * sz
    qz = cx * cy * sz - sx * sy * cz
    return [qx, qy, qz, qw]


def pack_glb(out_path, debug_tex_dir=None):
    face_png = make_face_texture(512)
    beanie_png = make_beanie_texture(256)
    hoodie_png = make_hoodie_texture(256)

    if debug_tex_dir is not None:
        os.makedirs(debug_tex_dir, exist_ok=True)
        with open(os.path.join(debug_tex_dir, "face_tex.png"), "wb") as f:
            f.write(face_png)
        with open(os.path.join(debug_tex_dir, "beanie_tex.png"), "wb") as f:
            f.write(beanie_png)
        with open(os.path.join(debug_tex_dir, "hoodie_tex.png"), "wb") as f:
            f.write(hoodie_png)

    head_geo = build_ellipsoid(0.44, 0.40, 0.42, rings=32, segs=48, front_u_center=True)

    cap_dome = build_ellipsoid(0.455, 0.34, 0.435, rings=20, segs=40, v_start=0.0, v_end=0.56)
    cap_brim = build_torus(0.435, 0.062, segs=40, sides=18)
    cap_pom = build_ellipsoid(0.115, 0.115, 0.115, rings=16, segs=24)
    beanie_geo = merge_parts(
        [
            (*cap_dome, (0.0, 0.12, -0.02), (-0.12, 0.0, 0.0)),
            (*cap_brim, (0.0, 0.10, -0.015), (-0.12, 0.0, 0.0)),
            (*cap_pom, (0.0, 0.47, -0.08), (0.0, 0.0, 0.0)),
        ]
    )

    headband = build_headband_arc(0.49, 0.49, 0.036, arc_segs=28, sides=16)
    ear_l = build_ellipsoid(0.085, 0.145, 0.145, rings=18, segs=28)
    ear_r = build_ellipsoid(0.085, 0.145, 0.145, rings=18, segs=28)
    headphones_shell_geo = merge_parts(
        [
            (*headband, (0.0, 0.05, 0.01), (0.0, 0.0, 0.0)),
            (*ear_l, (0.47, -0.01, 0.01), (0.0, 0.0, 0.0)),
            (*ear_r, (-0.47, -0.01, 0.01), (0.0, 0.0, 0.0)),
        ]
    )

    pad_l = build_torus(0.11, 0.036, segs=28, sides=14)
    pad_r = build_torus(0.11, 0.036, segs=28, sides=14)
    headphones_pad_geo = merge_parts(
        [
            (*pad_l, (0.415, -0.01, 0.01), (0.0, 0.0, math.pi * 0.5)),
            (*pad_r, (-0.415, -0.01, 0.01), (0.0, 0.0, math.pi * 0.5)),
        ]
    )

    torso_main = build_pear_torso(rings=28, segs=40)
    collar = build_torus(0.24, 0.055, segs=32, sides=14)
    hood_back = build_ellipsoid(0.24, 0.16, 0.16, rings=16, segs=24)
    torso_geo = merge_parts(
        [
            (*torso_main, (0.0, 0.0, 0.0), (0.0, 0.0, 0.0)),
            (*collar, (0.0, 0.25, 0.0), (0.0, 0.0, 0.0)),
            (*hood_back, (0.0, 0.16, -0.22), (0.25, 0.0, 0.0)),
        ]
    )

    arm_geo = build_capsule(0.095, 0.14, rings=10, segs=24)
    hand_geo = build_ellipsoid(0.088, 0.088, 0.088, rings=14, segs=20)
    boot_geo = build_boot()

    bin_data = bytearray()
    buffer_views = []
    accessors = []

    def add_buffer_view(raw_bytes, target=None):
        while len(bin_data) % 4 != 0:
            bin_data.append(0)
        offset = len(bin_data)
        bin_data.extend(raw_bytes)
        bv = {"buffer": 0, "byteOffset": offset, "byteLength": len(raw_bytes)}
        if target is not None:
            bv["target"] = target
        idx = len(buffer_views)
        buffer_views.append(bv)
        return idx

    def add_mesh_primitive(geo, mat_idx):
        positions, normals, uvs, indices = geo
        pos_bytes = bytearray()
        norm_bytes = bytearray()
        uv_bytes = bytearray()
        idx_bytes = bytearray()

        min_p = [1e30, 1e30, 1e30]
        max_p = [-1e30, -1e30, -1e30]
        for p in positions:
            for k in range(3):
                if p[k] < min_p[k]:
                    min_p[k] = p[k]
                if p[k] > max_p[k]:
                    max_p[k] = p[k]
            pos_bytes.extend(struct.pack("<fff", p[0], p[1], p[2]))
        for n in normals:
            norm_bytes.extend(struct.pack("<fff", n[0], n[1], n[2]))
        for uv in uvs:
            uv_bytes.extend(struct.pack("<ff", uv[0], uv[1]))
        use_u16 = len(positions) <= 65535
        idx_fmt = "<H" if use_u16 else "<I"
        idx_component_type = 5123 if use_u16 else 5125
        for i in indices:
            idx_bytes.extend(struct.pack(idx_fmt, i))

        pos_bv = add_buffer_view(pos_bytes, 34962)
        norm_bv = add_buffer_view(norm_bytes, 34962)
        uv_bv = add_buffer_view(uv_bytes, 34962)
        idx_bv = add_buffer_view(idx_bytes, 34963)

        pos_acc = len(accessors)
        accessors.append(
            {
                "bufferView": pos_bv,
                "componentType": 5126,
                "count": len(positions),
                "type": "VEC3",
                "min": min_p,
                "max": max_p,
            }
        )
        norm_acc = len(accessors)
        accessors.append(
            {
                "bufferView": norm_bv,
                "componentType": 5126,
                "count": len(normals),
                "type": "VEC3",
            }
        )
        uv_acc = len(accessors)
        accessors.append(
            {
                "bufferView": uv_bv,
                "componentType": 5126,
                "count": len(uvs),
                "type": "VEC2",
            }
        )
        idx_acc = len(accessors)
        accessors.append(
            {
                "bufferView": idx_bv,
                "componentType": idx_component_type,
                "count": len(indices),
                "type": "SCALAR",
            }
        )
        return {
            "attributes": {
                "POSITION": pos_acc,
                "NORMAL": norm_acc,
                "TEXCOORD_0": uv_acc,
            },
            "indices": idx_acc,
            "material": mat_idx,
            "mode": 4,
        }

    face_bv = add_buffer_view(face_png)
    beanie_bv = add_buffer_view(beanie_png)
    hoodie_bv = add_buffer_view(hoodie_png)

    images = [
        {"bufferView": face_bv, "mimeType": "image/png", "name": "face_tex"},
        {"bufferView": beanie_bv, "mimeType": "image/png", "name": "beanie_tex"},
        {"bufferView": hoodie_bv, "mimeType": "image/png", "name": "hoodie_tex"},
    ]
    samplers = [{"magFilter": 9729, "minFilter": 9729, "wrapS": 10497, "wrapT": 10497}]
    textures = [
        {"sampler": 0, "source": 0},
        {"sampler": 0, "source": 1},
        {"sampler": 0, "source": 2},
    ]

    materials = [
        {
            "name": "face",
            "pbrMetallicRoughness": {
                "baseColorFactor": [1.0, 1.0, 1.0, 1.0],
                "baseColorTexture": {"index": 0},
                "metallicFactor": 0.0,
                "roughnessFactor": 0.85,
            },
        },
        {
            "name": "beanie",
            "pbrMetallicRoughness": {
                "baseColorFactor": [1.0, 1.0, 1.0, 1.0],
                "baseColorTexture": {"index": 1},
                "metallicFactor": 0.0,
                "roughnessFactor": 0.9,
            },
        },
        {
            "name": "hoodie",
            "pbrMetallicRoughness": {
                "baseColorFactor": [1.0, 1.0, 1.0, 1.0],
                "baseColorTexture": {"index": 2},
                "metallicFactor": 0.0,
                "roughnessFactor": 0.85,
            },
        },
        {
            "name": "headphones_shell",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.96, 0.64, 0.05, 1.0],
                "metallicFactor": 0.1,
                "roughnessFactor": 0.4,
            },
        },
        {
            "name": "headphones_pad",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.04, 0.06, 0.10, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.8,
            },
        },
        {
            "name": "hands",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.94, 0.72, 0.54, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.85,
            },
        },
        {
            "name": "boots",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.82, 0.14, 0.08, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.7,
            },
        },
    ]

    meshes = [
        {"name": "head", "primitives": [add_mesh_primitive(head_geo, 0)]},
        {"name": "beanie", "primitives": [add_mesh_primitive(beanie_geo, 1)]},
        {
            "name": "headphones",
            "primitives": [
                add_mesh_primitive(headphones_shell_geo, 3),
                add_mesh_primitive(headphones_pad_geo, 4),
            ],
        },
        {"name": "torso", "primitives": [add_mesh_primitive(torso_geo, 2)]},
        {"name": "arm", "primitives": [add_mesh_primitive(arm_geo, 2)]},
        {"name": "hand", "primitives": [add_mesh_primitive(hand_geo, 5)]},
        {"name": "boot", "primitives": [add_mesh_primitive(boot_geo, 6)]},
    ]

    nodes = [
        {"name": "mascot_root", "children": [1, 4, 5, 7, 9, 10]},
        {"name": "head", "mesh": 0, "translation": [0.0, 1.08, 0.0], "children": [2, 3]},
        {"name": "beanie", "mesh": 1, "translation": [0.0, 0.04, 0.0]},
        {"name": "headphones", "mesh": 2, "translation": [0.0, 0.01, 0.0]},
        {"name": "torso", "mesh": 3, "translation": [0.0, 0.46, 0.0]},
        {
            "name": "arm_left",
            "mesh": 4,
            "translation": [0.38, 0.52, 0.03],
            "rotation": quat_from_euler(-0.22, 0.0, 0.42),
            "children": [6],
        },
        {"name": "hand_left", "mesh": 5, "translation": [0.0, -0.22, 0.0]},
        {
            "name": "arm_right",
            "mesh": 4,
            "translation": [-0.38, 0.52, 0.03],
            "rotation": quat_from_euler(-0.22, 0.0, -0.42),
            "children": [8],
        },
        {"name": "hand_right", "mesh": 5, "translation": [0.0, -0.22, 0.0]},
        {
            "name": "boot_left",
            "mesh": 6,
            "translation": [0.175, 0.0, 0.04],
            "rotation": quat_from_euler(0.0, 0.14, 0.0),
        },
        {
            "name": "boot_right",
            "mesh": 6,
            "translation": [-0.175, 0.0, 0.04],
            "rotation": quat_from_euler(0.0, -0.14, 0.0),
        },
    ]

    while len(bin_data) % 4 != 0:
        bin_data.append(0)

    gltf = {
        "asset": {"version": "2.0", "generator": "tattie-gen-mascot"},
        "scene": 0,
        "scenes": [{"name": "mascot", "nodes": [0]}],
        "nodes": nodes,
        "meshes": meshes,
        "materials": materials,
        "textures": textures,
        "images": images,
        "samplers": samplers,
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{"byteLength": len(bin_data)}],
    }

    json_bytes = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    while len(json_bytes) % 4 != 0:
        json_bytes += b" "

    total_length = 12 + 8 + len(json_bytes) + 8 + len(bin_data)
    header = struct.pack("<III", 0x46546C67, 2, total_length)
    json_chunk = struct.pack("<II", len(json_bytes), 0x4E4F534A) + json_bytes
    bin_chunk = struct.pack("<II", len(bin_data), 0x004E4942) + bytes(bin_data)

    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(header)
        f.write(json_chunk)
        f.write(bin_chunk)


if __name__ == "__main__":
    script_dir = os.path.dirname(os.path.abspath(__file__))
    repo_root = os.path.dirname(script_dir)
    out_glb = os.path.join(repo_root, "assets", "mascot.glb")
    pack_glb(out_glb)
    print(f"wrote {out_glb} ({os.path.getsize(out_glb)} bytes)")
