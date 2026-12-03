#!/bin/sh
exec "${LUAJIT:-luajit}" "$(dirname "$0")/smoke.lua" "$@"
