#!/usr/bin/env python3
"""把旧版本压缩包递归解压到 old_versions/。

旧版本被套了两层压缩：外层一个大 zip，里面还有若干 zip，
每个内层 zip 解开才是真正的旧版本。

用法:
    python3 tools/import_old_versions.py <旧版本压缩包.zip> [输出目录]

行为:
    · 外层压缩包解到 <输出目录>/<包名>/；
    · 每发现一个内层 zip，就解到与它同名的文件夹，然后删掉该内层 zip；
    · 最多递归 8 层，外层原始压缩包不会被删除；
    · 自动跳过 __MACOSX 等 macOS 元数据，并尽量还原中文文件名。
"""
import os
import sys
import zipfile

DEFAULT_DEST = "old_versions"
MAX_DEPTH = 8


def real_name(info):
    """zip 里的文件名：未标记 UTF-8 的通常是 GBK 编码。"""
    name = info.filename
    if info.flag_bits & 0x800:
        return name
    try:
        raw = name.encode("cp437")
    except UnicodeEncodeError:
        return name
    for enc in ("gbk", "utf-8"):
        try:
            return raw.decode(enc)
        except UnicodeDecodeError:
            continue
    return name


def extract(zpath, outdir):
    os.makedirs(outdir, exist_ok=True)
    with zipfile.ZipFile(zpath) as zf:
        for info in zf.infolist():
            name = real_name(info).replace("\\", "/")
            if name.startswith("__MACOSX/") or name.split("/")[0] == ".DS_Store":
                continue
            target = os.path.join(outdir, name)
            if name.endswith("/"):
                os.makedirs(target, exist_ok=True)
                continue
            parent = os.path.dirname(target)
            if parent:
                os.makedirs(parent, exist_ok=True)
            with zf.open(info) as src, open(target, "wb") as dst:
                dst.write(src.read())


def find_zips(root):
    found = []
    for cur, _, files in os.walk(root):
        for f in files:
            if f.lower().endswith(".zip"):
                found.append(os.path.join(cur, f))
    return found


def single_root(zpath):
    """压缩包内所有条目都在同一个顶层文件夹下时返回该文件夹名，否则 None。"""
    tops = set()
    has_dir = False
    with zipfile.ZipFile(zpath) as zf:
        for info in zf.infolist():
            name = real_name(info).replace("\\", "/")
            if name.startswith("__MACOSX/"):
                continue
            tops.add(name.split("/")[0])
            if "/" in name:
                has_dir = True
            if len(tops) > 1:
                return None
    return tops.pop() if has_dir and len(tops) == 1 else None


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    src = os.path.abspath(sys.argv[1])
    dest = os.path.abspath(sys.argv[2] if len(sys.argv) > 2 else DEFAULT_DEST)
    if not os.path.isfile(src):
        print("找不到压缩包:", src)
        return 1
    os.makedirs(dest, exist_ok=True)

    processed = set(find_zips(dest))  # 目录里原有的压缩包不重复处理
    queue = [src]
    depth = 0
    while queue and depth < MAX_DEPTH:
        depth += 1
        for z in queue:
            stem = os.path.splitext(os.path.basename(z))[0]
            if z == src:
                outdir = os.path.join(dest, stem)
            else:
                outdir = os.path.join(os.path.dirname(z), stem)
            if single_root(z):
                outdir = os.path.dirname(outdir)  # 包内已有顶层文件夹，避免套娃
            print("[%d] %s -> %s" % (depth, os.path.relpath(z, os.getcwd()), outdir))
            extract(z, outdir)
            processed.add(z)
            if z != src:
                os.remove(z)  # 内层压缩包已解开，删除以免重复
        queue = [z for z in find_zips(dest) if z not in processed]

    if queue:
        print("警告: 递归超过 %d 层，剩余未解压: %s" % (MAX_DEPTH, queue))
    print("完成，旧版本位于:", dest)
    return 0


if __name__ == "__main__":
    sys.exit(main())
