.DELETE_ON_ERROR:
CROSS    := x86_64-w64-mingw32-
CC       := $(CROSS)gcc
WINDRES  := $(CROSS)windres
MAKENSIS := makensis
AAS 	 := aas-sign

VERSION_MAJOR := 1
VERSION_MINOR := 0
VERSION_PATCH := 3
VERSION_BUILD := 0
VERSION       := $(VERSION_MAJOR).$(VERSION_MINOR).$(VERSION_PATCH)
VERSION_FULL  := $(VERSION).$(VERSION_BUILD)

CFLAGS    := -std=c23 -Wall -Wextra -Wconversion -Oz
LDFLAGS   := -s -municode -mwindows
LDLIBS    := -ldwmapi -lgdi32 -lshell32 -luser32
RCFLAGS   := -I src \
  -DVERSION_MAJOR=$(VERSION_MAJOR) \
  -DVERSION_MINOR=$(VERSION_MINOR) \
  -DVERSION_PATCH=$(VERSION_PATCH) \
  -DVERSION_BUILD=$(VERSION_BUILD)
NSISFLAGS := /DVERSION=$(VERSION) /DVERSION_FULL=$(VERSION_FULL)
SIGNFLAGS :=

.PHONY: all uiaccess installer-user installer-uiaccess installers clean

dumb_alt_tab-unsigned.exe: src/dumb_alt_tab.c dumb_alt_tab.res
	$(CC) $(CFLAGS) $(LDFLAGS) $^ -o $@ $(LDLIBS)

uiaccess: dumb_alt_tab_uiaccess-unsigned.exe
dumb_alt_tab_uiaccess-unsigned.exe: src/dumb_alt_tab.c dumb_alt_tab_uiaccess.res
	$(CC) $(CFLAGS) $(LDFLAGS) $^ -o $@ $(LDLIBS)

dumb_alt_tab.res: src/dumb_alt_tab.rc
	$(WINDRES) $(RCFLAGS) src/dumb_alt_tab.rc -O coff -o $@

dumb_alt_tab_uiaccess.res: src/dumb_alt_tab.rc src/dumb_alt_tab.manifest
	$(WINDRES) $(RCFLAGS) -DUIACCESS src/dumb_alt_tab.rc -O coff -o $@

dumb_alt_tab.exe: dumb_alt_tab-unsigned.exe
	cp dumb_alt_tab-unsigned.exe dumb_alt_tab.exe
	$(AAS) sign $(SIGNFLAGS) dumb_alt_tab.exe

dumb_alt_tab_uiaccess.exe: dumb_alt_tab_uiaccess-unsigned.exe
	cp dumb_alt_tab_uiaccess-unsigned.exe dumb_alt_tab_uiaccess.exe
	$(AAS) sign $(SIGNFLAGS) dumb_alt_tab_uiaccess.exe

installer-user: dumb_alt_tab_user_setup.exe
dumb_alt_tab_user_setup.exe: dumb_alt_tab.exe src/dumb-alt-tab-user.nsi
	$(MAKENSIS) $(NSISFLAGS) src/dumb-alt-tab-user.nsi
	$(AAS) sign $(SIGNFLAGS) dumb_alt_tab_user_setup.exe

installer-uiaccess: dumb_alt_tab_uiaccess_setup.exe
dumb_alt_tab_uiaccess_setup.exe: dumb_alt_tab_uiaccess.exe src/dumb-alt-tab-uiaccess.nsi
	$(MAKENSIS) $(NSISFLAGS) src/dumb-alt-tab-uiaccess.nsi
	$(AAS) sign $(SIGNFLAGS) dumb_alt_tab_uiaccess_setup.exe

all: dumb_alt_tab.exe dumb_alt_tab_uiaccess.exe
installers: installer-user installer-uiaccess

clean:
	$(RM) \
	  dumb_alt_tab-unsigned.exe dumb_alt_tab.exe \
	  dumb_alt_tab_uiaccess-unsigned.exe dumb_alt_tab_uiaccess.exe \
	  dumb_alt_tab_user_setup.exe dumb_alt_tab_uiaccess_setup.exe \
	  dumb_alt_tab.res dumb_alt_tab_uiaccess.res
