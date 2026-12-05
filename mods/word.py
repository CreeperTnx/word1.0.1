"""Python 实体脚本接口。

脚本里 ``import word`` 即可使用下面这些函数。
每个函数发出一条指令，由游戏端（mods/python_entity.c）执行。
"""

import math

_state = {}


def _set(state):
    """由运行器在每帧调用，注入最新状态。脚本不要直接调用。"""
    global _state
    _state = state


# ---------------------------------------------------------------- 查询

def state():
    """返回本帧的完整状态字典（x / z / hp / t / player / hostiles / items）。"""
    return dict(_state)


def pos():
    """实体当前坐标 (x, z)。"""
    return (_state.get("x", 0.0), _state.get("z", 0.0))


def hp():
    """实体当前血量。"""
    return _state.get("hp", 0.0)


def player():
    """玩家坐标 (x, z)。"""
    p = _state.get("player", [0.0, 0.0])
    return (p[0], p[1])


def hostiles(radius=10.0):
    """半径内的敌对怪物，按距离由近到远：[(下标, x, z), ...]"""
    x, z = pos()
    found = []
    for e in _state.get("hostiles", []):
        d = math.hypot(e[1] - x, e[2] - z)
        if d <= radius:
            found.append((d, e[0], e[1], e[2]))
    found.sort()
    return [(idx, ex, ez) for _, idx, ex, ez in found]


def items(radius=5.0):
    """半径内的掉落物：[(物品 id, x, z), ...]"""
    x, z = pos()
    out = []
    for it in _state.get("items", []):
        if math.hypot(it[1] - x, it[2] - z) <= radius:
            out.append((it[0], it[1], it[2]))
    return out


def distance_to_player():
    """到玩家的距离。"""
    x, z = pos()
    px, pz = player()
    return math.hypot(px - x, pz - z)


# ---------------------------------------------------------------- 指令

def move(dx, dz):
    """移动指令：相对当前位置移动 (dx, dz)。"""
    print("M %.4f %.4f" % (float(dx), float(dz)), flush=True)


def kill(idx=None):
    """击杀指令：击杀指定实体；不传下标则击杀 12 米内最近的敌对怪物。"""
    if idx is None:
        print("K", flush=True)
    else:
        print("K %d" % int(idx), flush=True)


def pickup(radius=2.5):
    """搜取指令：把半径内的掉落物收进玩家背包。"""
    print("P %.2f" % float(radius), flush=True)


def say(text):
    """在游戏消息栏说一句话。"""
    print("S %s" % str(text).replace("\n", " "), flush=True)
