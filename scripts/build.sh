#!/bin/sh
# Builds dist/moonbow-module.tar.gz.
# On an ARM Linux machine this works as is. To cross-compile, set
# CC=aarch64-linux-gnu-gcc.
set -e
cd "$(dirname "$0")/.."
rm -rf dist
mkdir -p dist/moonbow
${CC:-gcc} -O3 ${CPU:--mcpu=cortex-a72} -shared -fPIC -Wl,-Bsymbolic -Wall \
    src/moonbow.c -o dist/moonbow/dsp.so -lm
cp src/module.json src/help.json src/check.py dist/moonbow/
tar -czf dist/moonbow-module.tar.gz -C dist moonbow
echo "Built dist/moonbow-module.tar.gz"
