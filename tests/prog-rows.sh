#!/bin/sh
exec "${LUAJIT:-luajit}" "$(dirname "$0")/prog-rows.lua" "$@"
