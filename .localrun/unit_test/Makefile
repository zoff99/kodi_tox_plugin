# Unit tests for the native code, see README.md
#
#   make test    build and run the tests
#   make asan    the same with AddressSanitizer and UndefinedBehaviorSanitizer
#   make tsan    the same with ThreadSanitizer

CC ?= gcc
PKG_CONFIG ?= pkg-config

# FFmpeg and x264 of the system. toxcore is not needed, the headers in ../tox
# are enough, the functions are faked
LIB_CFLAGS := $(shell $(PKG_CONFIG) --cflags libavformat libavcodec libavutil x264)
LIB_LIBS := $(shell $(PKG_CONFIG) --libs libavformat libavcodec libavutil x264)

SANITIZE :=
# the last flag: FFmpeg before version 7 declares the output callback of
# koditox_stream.c without "const", this is harmless
CFLAGS := -g -O1 -pthread -D_GNU_SOURCE -Wall -I.. $(LIB_CFLAGS) $(SANITIZE) \
	-Wno-incompatible-pointer-types
LDLIBS := $(LIB_LIBS) -lpthread -lm

BUILD := build
TESTS := test_mixer test_stream test_grid test_calls

# the files that every test program needs
test_mixer_SRC := test_mixer.c ../koditox_mixer.c
test_stream_SRC := test_stream.c h264_helper.c log_stub.c ../koditox_stream.c
test_grid_SRC := test_grid.c h264_helper.c log_stub.c ../koditox_grid.c \
	../koditox_stream.c
test_calls_SRC := test_calls.c h264_helper.c fake_tox.c ../koditox_grid.c \
	../koditox_mixer.c ../koditox_stream.c

HEADERS := $(wildcard *.h ../*.h)

.PHONY: all test asan tsan clean

all: $(addprefix $(BUILD)/,$(TESTS))

.SECONDEXPANSION:
$(BUILD)/%: $$($$*_SRC) $(HEADERS) Makefile
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $($*_SRC) $(LDLIBS)

# run all of them, and fail at the end if one of them failed
test: all
	@result=0; \
	for test in $(TESTS); \
	do \
		echo "=== $$test ==="; \
		./$(BUILD)/$$test || result=1; \
	done; \
	exit $$result

asan:
	$(MAKE) clean
	$(MAKE) test SANITIZE="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"

tsan:
	$(MAKE) clean
	TSAN_OPTIONS="suppressions=$(CURDIR)/tsan.supp halt_on_error=0" \
		$(MAKE) test SANITIZE="-fsanitize=thread -fno-omit-frame-pointer"

clean:
	rm -rf $(BUILD)
