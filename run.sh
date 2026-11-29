#!/bin/bash

cmake --build build --target gyar || exit 1
echo "BUILT"
./build/bin/gyar $@
