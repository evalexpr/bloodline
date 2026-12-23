BLOOD ?= blood
NATIVE = sdl2 cairo freetype2 libjpeg

.PHONY: build test check verify window-test
build:
	pkg-config --exists $(NATIVE)
	$(BLOOD) build --release -o bloodline

check:
	$(BLOOD) check
	$(BLOOD) lint

test:
	$(BLOOD) test

window-test:
	mkdir -p out
	$(CC) -O2 -o out/window-test tests/window.c $$(pkg-config --cflags --libs $(NATIVE)) -lm
	cd out && SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software ./window-test

verify: build
	BLOOD="$(BLOOD)" python3 verify.py --controls
