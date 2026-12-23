# Glyph — a pure C interpreter, its front-end language, terminal/graphical
# browsers, local HTTP API and native macOS editor window.

CC ?= clang
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic
CPPFLAGS += -I解释器/C语言版/include -I解释器/C语言版/src \
            -I浏览器/C语言版/include -I浏览器/C语言版/src
LDLIBS += -lm

CORE = 解释器/C语言版/src/lexer.c 解释器/C语言版/src/parser.c \
       解释器/C语言版/src/interp.c 解释器/C语言版/src/front.c \
       解释器/C语言版/src/util.c
CLI = 解释器/C语言版/src/main.c
HTTP = 解释器/C语言版/src/http.c
BROWSER = 浏览器/C语言版/src/tui.c 浏览器/C语言版/src/browser.c
APP = 浏览器/C语言版/src/app.c
CLI_FRAMEWORKS = -framework AppKit -framework Foundation \
                 -framework CoreGraphics -framework CoreText

GLYPH_BIN = 解释器/可执行程序/glyph
APP_BUNDLE = 浏览器/可执行程序/Glyph.app
APP_BIN = $(APP_BUNDLE)/Contents/MacOS/Glyph
INFO_PLIST = 浏览器/C语言版/Info.plist
TEST_BIN = .build/test_glyph

LANG_HEADERS = 解释器/C语言版/include/glyph.h \
               解释器/C语言版/include/examples_embedded.h \
               解释器/C语言版/src/internal.h 解释器/C语言版/src/front.h \
               解释器/C语言版/src/http.h
BROWSER_HEADERS = 浏览器/C语言版/include/browser_gfront.h \
                  浏览器/C语言版/src/tui.h 浏览器/C语言版/src/browser.h

.PHONY: all glyph app test clean run examples

all: glyph app

glyph: $(GLYPH_BIN)

$(GLYPH_BIN): $(CLI) $(CORE) $(HTTP) $(BROWSER) $(LANG_HEADERS) $(BROWSER_HEADERS)
	mkdir -p "$(dir $@)"
	$(CC) $(CPPFLAGS) $(CFLAGS) $(CLI) $(CORE) $(HTTP) $(BROWSER) $(LDLIBS) \
	      $(CLI_FRAMEWORKS) -pthread -o "$@"

# A double-clickable native macOS application. The app is pure C; it reaches
# AppKit through the system Objective-C runtime, with no .m, nib, HTML or
# JavaScript. One .app bundle contains the editor window and its native menu.
app: $(APP_BIN)

$(APP_BIN): $(APP) $(CORE) $(LANG_HEADERS) $(INFO_PLIST)
	mkdir -p "$(dir $@)"
	$(CC) $(CPPFLAGS) $(CFLAGS) $(APP) $(CORE) $(LDLIBS) \
	      -framework AppKit -framework Foundation -framework CoreGraphics \
	      -o "$@"
	cp "$(INFO_PLIST)" "$(APP_BUNDLE)/Contents/Info.plist"
	@printf '%s\n' 'APPL????' > "$(APP_BUNDLE)/Contents/PkgInfo"
	@touch "$(APP_BUNDLE)"
	@codesign --force --sign - "$(APP_BUNDLE)" >/dev/null 2>&1 || true

test: $(TEST_BIN) $(GLYPH_BIN) $(APP_BIN)
	$(TEST_BIN)
	"$(APP_BIN)" --self-test

$(TEST_BIN): 测试/test_glyph.c $(CORE) $(LANG_HEADERS)
	mkdir -p "$(dir $@)"
	$(CC) $(CPPFLAGS) $(CFLAGS) 测试/test_glyph.c $(CORE) $(LDLIBS) -o "$@"

run: $(GLYPH_BIN)
	"$(GLYPH_BIN)"

examples: $(GLYPH_BIN)
	@for f in 示例/*.gph; do echo "── $$f"; "$(GLYPH_BIN)" run "$$f" || exit $$?; done

clean:
	rm -rf "$(GLYPH_BIN)" "$(APP_BUNDLE)" .build
