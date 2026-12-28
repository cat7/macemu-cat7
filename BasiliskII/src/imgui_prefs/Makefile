# Dear ImGui/SDL3 settings editor for Basilisk II and SheepShaver
#   make                    -> BasiliskIIPrefs (or .exe), needs ../Unix or ../Windows configured
#   make EMU=sheepshaver    -> SheepShaverPrefs (or .exe), needs SheepShaver's Unix or Windows configured
#   make [EMU=...] bundle   -> macOS: "Basilisk II Settings.app" or "SheepShaver Settings.app"

EMU ?= basilisk

IMGUI = imgui
IMGUI_SRCS = $(IMGUI)/imgui.cpp $(IMGUI)/imgui_draw.cpp $(IMGUI)/imgui_tables.cpp $(IMGUI)/imgui_widgets.cpp \
	$(IMGUI)/imgui_impl_sdl3.cpp $(IMGUI)/imgui_impl_sdlrenderer3.cpp

ifeq ($(EMU),sheepshaver)
SRC = ../../../SheepShaver/src
NAME = SheepShaverPrefs
APPNAME = SheepShaver Settings
ICON = $(SRC)/MacOSX/SheepShaver.icns
BUNDLE_ID = net.cebix.sheepshaver.settings
EMU_DEFS = -I$(SRC)/kpx_cpu/include -I$(SRC)/kpx_cpu/src
OBJ = obj-sheepshaver
else
SRC = ..
NAME = BasiliskIIPrefs
APPNAME = Basilisk II Settings
ICON = ../MacOSX/BasiliskII.icns
BUNDLE_ID = net.cebix.basiliskii.settings
EMU_DEFS =
OBJ = obj
endif

ifeq ($(OS),Windows_NT)
PLATFORM = $(SRC)/Windows
EXE = $(NAME).exe
PLAT_SRCS = $(PLATFORM)/prefs_windows.cpp $(PLATFORM)/util_windows.cpp drive_list_windows.cpp
# USE_JIT as in the emulator build: the JIT prefs get their defaults
PLAT_DEFS = -DHAVE_CONFIG_H -DWIN32 $(if $(shell grep -l -e -DUSE_JIT $(PLATFORM)/Makefile),-DUSE_JIT)
SDL_CFLAGS = $(shell pkg-config --cflags sdl3)
SDL_LIBS = -static-libgcc -static-libstdc++ $(shell pkg-config --libs sdl3) -lwinspool -lsetupapi -lcfgmgr32
else
PLATFORM = $(SRC)/Unix
EXE = $(NAME)
PLAT_SRCS = $(PLATFORM)/prefs_unix.cpp
# USE_JIT and CUPS (the host printer list) as in the emulator build
HAVE_CUPS := $(shell grep -l -e -DHAVE_CUPS $(PLATFORM)/Makefile)
PLAT_DEFS = -DHAVE_CONFIG_H $(if $(shell grep -l -e -DUSE_JIT $(PLATFORM)/Makefile),-DUSE_JIT) $(if $(HAVE_CUPS),-DHAVE_CUPS)
SDL_CFLAGS = $(shell pkg-config --cflags sdl3)
SDL_LIBS = $(shell pkg-config --libs sdl3) $(if $(HAVE_CUPS),-lcups)
ifeq ($(shell uname),Darwin)
# vmnet interface list, the names macOS shows for interfaces, the USB device list,
# the CD/DVD drives for SCSI passthrough
PLAT_SRCS += usb_list_macosx.mm drive_list_macosx.cpp
SDL_LIBS += -weak_framework vmnet -framework SystemConfiguration -framework CoreFoundation -framework Foundation -framework IOKit
endif
endif

CXXFLAGS = -O2 -g -std=gnu++17
CPPFLAGS = $(PLAT_DEFS) -I$(PLATFORM) -I$(SRC)/include -I$(SRC) -I. -I$(IMGUI) -I$(SRC)/CrossPlatform $(EMU_DEFS) $(SDL_CFLAGS)

SRCS = prefs_editor_imgui.cpp $(SRC)/prefs.cpp $(SRC)/prefs_items.cpp $(PLAT_SRCS) $(IMGUI_SRCS)
OBJS = $(addprefix $(OBJ)/,$(addsuffix .o,$(basename $(notdir $(SRCS)))))
vpath %.cpp . $(SRC) $(PLATFORM) $(IMGUI)
vpath %.mm .

$(EXE): $(OBJS)
	$(CXX) -o $@ $(OBJS) $(SDL_LIBS)

$(OBJ)/%.o: %.cpp | $(OBJ)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(OBJ)/%.o: %.mm | $(OBJ)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -fobjc-arc -c $< -o $@

$(OBJ):
	mkdir -p $(OBJ)

# macOS: the settings app with its own copy of SDL3
BUNDLE = $(APPNAME).app
SDL3_DYLIB = $(shell pkg-config --variable=libdir sdl3)/libSDL3.0.dylib

bundle: $(EXE) Info.plist
	rm -rf "$(BUNDLE)"
	mkdir -p "$(BUNDLE)/Contents/MacOS" "$(BUNDLE)/Contents/Frameworks" "$(BUNDLE)/Contents/Resources"
	cp $(EXE) "$(BUNDLE)/Contents/MacOS/"
	sed -e "s/BasiliskIIPrefs/$(NAME)/; s/Basilisk II Settings/$(APPNAME)/; s/net.cebix.basiliskii.settings/$(BUNDLE_ID)/; s/BasiliskII.icns/$(notdir $(ICON))/" \
		Info.plist > "$(BUNDLE)/Contents/Info.plist"
	cp $(ICON) "$(BUNDLE)/Contents/Resources/"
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
	rm -rf $(OBJ) $(EXE) "$(BUNDLE)"
