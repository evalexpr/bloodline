BLOOD ?= blood
NATIVE = sdl2 cairo freetype2 libturbojpeg libpcre2-8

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
	BLOOD_NO_VERDICT_CACHE=1 $(BLOOD) test -k "SDL window"

verify: build
	BLOOD="$(BLOOD)" python3 verify.py --controls
