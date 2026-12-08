# Prototype: Dear ImGui/SDL3 preferences editor for Basilisk II
# macOS/Linux: needs ../Unix configured; Windows (MINGW32): needs ../Windows configured
#   make            -> BasiliskIIPrefs (or BasiliskIIPrefs.exe)

IMGUI = imgui
IMGUI_SRCS = $(IMGUI)/imgui.cpp $(IMGUI)/imgui_draw.cpp $(IMGUI)/imgui_tables.cpp $(IMGUI)/imgui_widgets.cpp \
	$(IMGUI)/imgui_impl_sdl3.cpp $(IMGUI)/imgui_impl_sdlrenderer3.cpp

ifeq ($(OS),Windows_NT)
PLATFORM = ../Windows
EXE = BasiliskIIPrefs.exe
PLAT_SRCS = ../Windows/prefs_windows.cpp ../Windows/util_windows.cpp
# USE_JIT as in the emulator build: the JIT prefs get their defaults
PLAT_DEFS = -DHAVE_CONFIG_H -DWIN32 $(if $(shell grep -l -e -DUSE_JIT ../Windows/Makefile),-DUSE_JIT)
SDL_CFLAGS = $(shell pkg-config --cflags sdl3)
SDL_LIBS = -static-libgcc -static-libstdc++ $(shell pkg-config --libs sdl3)
else
PLATFORM = ../Unix
EXE = BasiliskIIPrefs
PLAT_SRCS = ../Unix/prefs_unix.cpp
PLAT_DEFS = -DHAVE_CONFIG_H $(if $(shell grep -l -e -DUSE_JIT ../Unix/Makefile),-DUSE_JIT)
SDL_CFLAGS = $(shell pkg-config --cflags sdl3)
SDL_LIBS = $(shell pkg-config --libs sdl3)
ifeq ($(shell uname),Darwin)
# vmnet interface list and the names macOS shows for interfaces
SDL_LIBS += -weak_framework vmnet -framework SystemConfiguration -framework CoreFoundation
endif
endif

CXXFLAGS = -O2 -g -std=gnu++17
CPPFLAGS = $(PLAT_DEFS) -I$(PLATFORM) -I../include -I. -I$(IMGUI) -I../CrossPlatform $(SDL_CFLAGS)

SRCS = prefs_editor_imgui.cpp ../prefs.cpp ../prefs_items.cpp $(PLAT_SRCS) $(IMGUI_SRCS)
OBJS = $(addprefix obj/,$(notdir $(SRCS:.cpp=.o)))
vpath %.cpp . .. $(PLATFORM) $(IMGUI)

$(EXE): $(OBJS)
	$(CXX) -o $@ $(OBJS) $(SDL_LIBS)

obj/%.o: %.cpp | obj
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

obj:
	mkdir -p obj

# macOS: "Basilisk II Settings.app" with its own copy of SDL3
BUNDLE = Basilisk II Settings.app
SDL3_DYLIB = $(shell pkg-config --variable=libdir sdl3)/libSDL3.0.dylib

bundle: $(EXE) Info.plist
	rm -rf "$(BUNDLE)"
	mkdir -p "$(BUNDLE)/Contents/MacOS" "$(BUNDLE)/Contents/Frameworks" "$(BUNDLE)/Contents/Resources"
	cp $(EXE) "$(BUNDLE)/Contents/MacOS/"
	cp Info.plist "$(BUNDLE)/Contents/"
	cp ../MacOSX/BasiliskII.icns "$(BUNDLE)/Contents/Resources/"
	cp "$(realpath $(SDL3_DYLIB))" "$(BUNDLE)/Contents/Frameworks/libSDL3.0.dylib"
	chmod u+w "$(BUNDLE)/Contents/Frameworks/libSDL3.0.dylib"
	install_name_tool -id @rpath/libSDL3.0.dylib "$(BUNDLE)/Contents/Frameworks/libSDL3.0.dylib"
	install_name_tool -change "$$(otool -L $(EXE) | awk '/libSDL3/ {print $$1}')" @rpath/libSDL3.0.dylib "$(BUNDLE)/Contents/MacOS/$(EXE)"
	-install_name_tool -delete_rpath "$(dir $(SDL3_DYLIB))" "$(BUNDLE)/Contents/MacOS/$(EXE)" 2>/dev/null
	-install_name_tool -delete_rpath "$(patsubst %/,%,$(dir $(SDL3_DYLIB)))" "$(BUNDLE)/Contents/MacOS/$(EXE)" 2>/dev/null
	install_name_tool -add_rpath @executable_path/../Frameworks "$(BUNDLE)/Contents/MacOS/$(EXE)"
	codesign --force --sign - "$(BUNDLE)/Contents/Frameworks/libSDL3.0.dylib"
	codesign --force --sign - "$(BUNDLE)"

clean:
	rm -rf obj $(EXE) "$(BUNDLE)"
