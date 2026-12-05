# =============================================================
# word — 开放世界游戏 构建脚本
#   make        编译主程序 + 示例模组
#   make run    编译并运行
#   make models 用 Blender 重新生成 assets/models/*.obj
#   make mods   只编译模组
#   make clean  清理
# =============================================================

CXX      = clang++
CC       = clang
CXXFLAGS = -std=c++17 -O2 -Wall -Wextra
MODFLAGS = -O2 -Wall

FRAMEWORKS = -framework Cocoa -framework OpenGL \
             -framework CoreText -framework CoreGraphics -framework QuartzCore \
             -framework AudioToolbox

BLENDER  = /Applications/Blender.app/Contents/MacOS/Blender

OBJ      = word.o render.o opengui.o model.o audio.o mac_window.o
MODS_SRC = mods/python_entity.c
MODS_OUT = mods/python_entity.dylib

all: word $(MODS_OUT)

word: $(OBJ)
	$(CXX) $(CXXFLAGS) $(OBJ) $(FRAMEWORKS) -o word

word.o: word.cpp word_api.h mac_window.h render.hpp opengui.hpp model.hpp audio.hpp
	$(CXX) $(CXXFLAGS) -c word.cpp -o word.o

render.o: render.cpp render.hpp
	$(CXX) $(CXXFLAGS) -x objective-c++ -c render.cpp -o render.o

opengui.o: opengui.cpp opengui.hpp render.hpp
	$(CXX) $(CXXFLAGS) -c opengui.cpp -o opengui.o

model.o: model.cpp model.hpp render.hpp
	$(CXX) $(CXXFLAGS) -c model.cpp -o model.o

audio.o: audio.cpp audio.hpp
	$(CXX) $(CXXFLAGS) -c audio.cpp -o audio.o

mac_window.o: mac_window.m mac_window.h word_api.h
	$(CXX) -O2 -Wall -Wextra -fobjc-arc -c mac_window.m -o mac_window.o

models:
	$(BLENDER) -b --factory-startup --python tools/gen_models.py

mods: $(MODS_OUT)

mods/%.dylib: mods/%.c word_api.h
	$(CC) $(MODFLAGS) -dynamiclib $< -o $@

run: all
	./word

selftest: all
	./word --selftest

clean:
	rm -f word *.o mods/*.dylib word.save word_*.save
