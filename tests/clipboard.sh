#!/bin/sh
exec "${LUAJIT:-luajit}" "$(dirname "$0")/clipboard.lua" "$@"
