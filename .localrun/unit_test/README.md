# Unit tests for the native code

They test the C files in `..` without Kodi and without a network:

| Test | Tests | Needs |
|---|---|---|
| `test_mixer` | `koditox_mixer.c` | nothing |
| `test_stream` | `koditox_stream.c` | FFmpeg, x264 |
| `test_grid` | `koditox_grid.c` | FFmpeg, x264 |
| `test_calls` | call handling in `koditox.c`, also with many threads | FFmpeg, x264 |

`fake_tox.c` replaces toxcore (only the headers in `../tox` are used).
Pictures are made with x264 and the grid picture is decoded again to check it.

## Run

Needs gcc, GNU make, pkg-config and the development packages of FFmpeg and
x264 (Debian/Ubuntu: `libavcodec-dev libavformat-dev libavutil-dev libx264-dev`,
and `libsodium-dev` for its header).

```
make test    # normal build
make asan    # AddressSanitizer + UndefinedBehaviorSanitizer
make tsan    # ThreadSanitizer, finds data races
```

Every command exits with an error if a test fails or a sanitizer reports
something. Known races go into `tsan.supp` (none at the moment).

## Add a test

Write a `static void test_something(void)` that uses `CHECK(condition)`
and add `RUN_TEST(test_something);` to `main()` of the file.
