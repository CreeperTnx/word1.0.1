#!/usr/bin/env python3
"""Python 实体运行器。

游戏端（mods/python_entity.c）为每个 Python 实体启动一个本进程：
  · stdin  每 0.15 秒一行 JSON 状态
  · stdout 回写指令行（M/K/P/S），见 mods/word.py

每次收到状态都会重新读取脚本文件并执行，所以编辑器里保存后立即生效。
"""

import json
import os
import sys
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

import word  # noqa: E402  （必须在 sys.path 追加之后导入）


def main():
    if len(sys.argv) < 2:
        print("E 运行器缺少脚本路径", flush=True)
        return 1

    path = sys.argv[1]
    ns = {"__name__": "__main__", "__file__": path, "word": word}
    last_err = None
    print("READY", flush=True)

    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            state = json.loads(line)
        except ValueError:
            continue

        word._set(state)
        try:
            with open(path, "r", encoding="utf-8") as f:
                src = f.read()
            exec(compile(src, path, "exec"), ns)
            last_err = None
        except Exception:
            msg = traceback.format_exc().strip().splitlines()[-1]
            if msg != last_err:            # 同一个错误只报一次，避免刷屏
                last_err = msg
                print("E %s" % msg.replace("\n", " "), flush=True)

    return 0


if __name__ == "__main__":
    sys.exit(main())
