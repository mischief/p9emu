#!/bin/sh
# Run the tests in a coverage build, and report line, function and branch
# coverage of the library. Needs gcovr. The reports go to build-cov/meson-logs.
set -e

cd "$(dirname "$0")"

if [ ! -d build-cov ]; then
	meson setup build-cov -Db_coverage=true --buildtype=debug \
	    -Dc_args=-fprofile-update=atomic -Dc_link_args=-fprofile-update=atomic "$@"
fi
ninja -C build-cov
# Counts from an earlier run would add to this one.
find build-cov -name '*.gcda' -exec rm -f {} +
meson test -C build-cov --num-processes "$(nproc 2>/dev/null || sysctl -n hw.ncpu)"

# One report at a time: each gcovr run reads the same .gcda files.
ninja -C build-cov coverage-html
ninja -C build-cov coverage-text

echo "--- library only (no tests, fuzz harnesses or programs) ---"
gcovr -r . build-cov -e 'test/' -e 'fuzz/' -e 'src/' -e 'build-cov/' \
    --exclude-unreachable-branches --print-summary \
    -o build-cov/meson-logs/coverage-lib.txt
echo "per file: build-cov/meson-logs/coverage-lib.txt"
echo "html: build-cov/meson-logs/coveragereport/index.html"
