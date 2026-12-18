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
TESTS := test_mixer test_stream test_grid test_recode test_calls

# the files that every test program needs
test_mixer_SRC := test_mixer.c ../koditox_mixer.c
test_stream_SRC := test_stream.c h264_helper.c log_stub.c ../koditox_stream.c
test_grid_SRC := test_grid.c h264_helper.c log_stub.c ../koditox_grid.c \
	../koditox_stream.c
test_recode_SRC := test_recode.c log_stub.c ../koditox_recode.c ../koditox_stream.c
test_calls_SRC := test_calls.c h264_helper.c fake_tox.c ../koditox_grid.c ../koditox_recode.c \
	../koditox_mixer.c ../koditox_stream.c

HEADERS := $(wildcard *.h ../*.h)

# test_calls.c includes koditox.c, so it must be built again when that changes
$(BUILD)/test_calls: ../koditox.c

.PHONY: all test asan tsan clean

all: $(addprefix $(BUILD)/,$(TESTS))

.SECONDEXPANSION:
$(BUILD)/%: $$($$*_SRC) $(HEADERS) Makefile
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $($*_SRC) $(LDLIBS)

# run all of them, then print a table and the total. Fails if a test failed
test: all
	@totals=$$(mktemp); \
	result=0; \
	for test in $(TESTS); \
	do \
		echo "=== $$test ==="; \
		TEST_TOTALS_FILE=$$totals ./$(BUILD)/$$test || result=1; \
	done; \
	green=""; red=""; off=""; \
	if [ -z "$$NO_COLOR" ] && { [ -n "$$FORCE_COLOR" ] || [ -t 1 ]; }; \
	then \
		green=$$(printf '\033[32m'); red=$$(printf '\033[31m'); off=$$(printf '\033[0m'); \
	fi; \
	echo; \
	echo "================ SUMMARY ================"; \
	awk -v green="$$green" -v red="$$red" -v off="$$off" ' \
		$$1 == "FAILED" { failed_list = failed_list "  " $$2 ": " $$3 "\n"; next } \
		{ \
			color = ($$3 == 0) ? green : red; \
			printf "%s%-14s %4d tests %4d passed %4d failed%s\n", color, $$1, $$2, $$2 - $$3, $$3, off; \
			run += $$2; bad += $$3 \
		} \
		END { \
			print "-----------------------------------------"; \
			color = (bad == 0) ? green : red; \
			printf "%s%-14s %4d tests %4d passed %4d failed%s\n", color, "TOTAL", run, run - bad, bad, off; \
			if (bad == 0) { printf "%sALL TESTS PASSED%s\n", green, off } \
			else { printf "%sTESTS FAILED:%s\n%s", red, off, failed_list } \
		}' $$totals; \
	rm -f $$totals; \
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
